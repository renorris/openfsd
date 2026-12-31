/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab: the active runway and the wind, which hang under their button in the row at the top. Real values stand grey in the fields until somebody
 * types over them. Whatever is set goes as the command that does it, so all who are in the session see it. See ui_sbxctl.h. */
#include "gui/ui_sbxctl.h"

#include <string.h>

#include "sweatbox/text.h"

#define PAD 14.0f
#define NAME_W 68.0f       /* the altitudes */
#define FIELD_W 62.0f
#define ROW_H 28.0f
#define FIELD_H 24.0f
#define SHUT_W 18.0f       /* the cross that gives the real wind back */
#define HEAD_H 20.0f
#define PART_H 9.0f        /* the line between the ground and what is above it */
#define FOOT_H (10.0f + 28.0f + 9.0f)
#define CARD_W (PAD + NAME_W + 3.0f * FIELD_W + 3.0f * CTL_GAP + SHUT_W + PAD)
#define GROUND_KT 99       /* what the command takes */
#define ALOFT_KT 250
#define SENT_S 3.0         /* so long what was sent stands there although the server does not say it yet */

enum { DIR = 0, KT, GUST, COLS };
static int id_of(unsigned row, int col) { return EDIT_WIND + (int)row * COLS + col; }
static int mine(int id) { return id >= EDIT_WIND && id < EDIT_WIND + (int)CTL_WIND_ROWS * COLS; }

/* ---- what the server says ---------------------------------------------------------------------- */

/* The wind at an airport: its AIRPORT has it, and the session that of its first one, which is all that an older server says. */
typedef struct {
    const char *wind;
    int from, report_min;
    uint32_t n;
    const v2_sbx_wind *aloft;
} air;

static air air_at(const ctl *t, const char *icao)
{
    const sbxc_airport *p = ctl_airports_known(t) ? sbxc_airport_of(sbw_box(t->w), icao) : NULL;
    const v2_sbx_session *s = t->s;
    air a = {"", 0, -1, 0, NULL};
    if (p != NULL) {
        a.wind = p->r.wind;
        a.from = p->r.wind_from;
        a.report_min = p->r.report_min;
        a.n = p->r.nwind;
        a.aloft = p->r.aloft;
    } else if (s != NULL && (icao[0] == '\0' || strcmp(icao, s->icao) == 0)) {
        a.wind = s->wind;
        a.from = s->wind_from;
        a.report_min = s->report_min;
        a.n = s->nwind;
        a.aloft = s->aloft;
    }
    return a;
}

const char *ctl_wind_at(const ctl *t, const char *icao) { return air_at(t, icao).wind; }

const char *ctl_in_use(const ctl *t, const char *icao, int *from)
{
    const char *at = icao[0] != '\0' ? icao : t->s != NULL ? t->s->icao : "";
    const sbxc_airport *p = ctl_airports_known(t) ? sbxc_airport_of(sbw_box(t->w), at) : NULL;
    if (from != NULL)
        *from = p != NULL && p->r.runways[0] != '\0' ? p->r.runway_from : 0;
    return p != NULL ? p->r.runways : "";
}

void ctl_active(const ctl *t, const char *icao, char out[SBX_NAME_MAX + 1])
{
    const char *all = ctl_in_use(t, icao, NULL);
    const size_t n = strcspn(all, " ");
    out[0] = '\0';
    if (n <= SBX_NAME_MAX) {
        memcpy(out, all, n);
        out[n] = '\0';
    }
}

/* The one on the button: the map is there. */
static const char *here(const ctl *t) { return t->ground.at[0] != '\0' ? t->ground.at : t->s->icao; }

/* "270/15G25" into the three fields; calm: only the speed. */
static void split(const char *z, char out[COLS][CTL_WIND_CAP])
{
    int c = DIR;
    size_t n = 0;
    memset(out, 0, COLS * CTL_WIND_CAP);
    if (*z == '\0')
        out[KT][0] = '0';
    for (; *z != '\0'; z++)
        if ((c == DIR && *z == '/') || (c == KT && *z == 'G')) {
            c++;
            n = 0;
        } else if (n + 1u < CTL_WIND_CAP)
            out[c][n++] = *z;
}

/* The rows are those of the airport now. What somebody types stays, what was sent until the server says it. */
static void take(ctl *t)
{
    ctl_wind *w = &t->wind;
    const air a_here = air_at(t, here(t));
    static ctl_wind_row old[CTL_WIND_ROWS];
    unsigned i, k, n = w->session == t->s->id && strcmp(w->icao, here(t)) == 0 ? w->n : 0;
    int c;
    memcpy(old, w->row, sizeof old);
    w->session = t->s->id;
    gw_copy(w->icao, sizeof w->icao, here(t));
    w->n = 1u + NK_MIN(a_here.n, (uint32_t)(CTL_WIND_ROWS - 1u));
    for (i = 0; i < w->n; i++) {
        ctl_wind_row *r = &w->row[i], is;
        const v2_sbx_wind *a = i > 0 ? &a_here.aloft[i - 1u] : NULL;
        memset(&is, 0, sizeof is);
        if (a == NULL) {
            is.hand = a_here.from == V2_SBX_WIND_BY_HAND;
            split(a_here.wind, is.now);
        } else {
            is.ft = a->ft;
            is.hand = a->hand != 0;
            if (a->kt > 0)
                ctl_num(is.now[DIR], CTL_WIND_CAP, a->dir, 3);
            ctl_num(is.now[KT], CTL_WIND_CAP, a->kt, 0);
        }
        memcpy(is.was, is.hand ? is.now : is.was, sizeof is.was);
        memcpy(is.text, is.was, sizeof is.text);
        for (k = 0; k < n && old[k].ft != is.ft; k++)
            ;
        if (k < n && memcmp(old[k].was, is.was, sizeof is.was) == 0) { /* nothing new of it */
            is.sent = old[k].sent > 0.0 && t->now - old[k].sent < SENT_S ? old[k].sent : 0.0;
            memcpy(is.text, old[k].text, sizeof is.text);
        } else if (k < n && old[k].sent <= 0.0)
            for (c = 0; c < COLS; c++) /* another instructor was faster: what is typed here is still typed */
                if (strcmp(old[k].text[c], old[k].was[c]) != 0)
                    memcpy(is.text[c], old[k].text[c], sizeof is.text[c]);
        *r = is;
    }
}

/* ---- what is typed ----------------------------------------------------------------------------- */

static int number(const char *z, int most)
{
    int v;
    return slice_to_int(slice_cstr(z), 0, most, &v) == 0 ? v : -1;
}

/* Has somebody changed it? "90" is "090". */
static int changed(const ctl_wind_row *r, int c)
{
    int v = number(r->text[c], ALOFT_KT + 360);
    return strcmp(r->text[c], r->was[c]) != 0 && (v < 0 || v != number(r->was[c], ALOFT_KT + 360));
}

/* The gusts that stand there grey: those of the report, as long as the wind is not as fast. A wind that was set has them in the field, or none. */
static int gusts(const ctl_wind_row *r)
{
    int g = r->hand ? -1 : number(r->now[GUST], GROUND_KT);
    return g > number(r->text[KT][0] != '\0' ? r->text[KT] : r->now[KT], GROUND_KT) ? g : 0;
}

/* A row as the command says it: "280/90". 0: nothing is to be sent for it, 1: that, -1: it is wrong, *bad the field. */
static int typed(const ctl_wind_row *r, int real, char *out, size_t cap, int *bad)
{
    const char *f[COLS];
    int c, some = 0, empty = 1, dir = 0, kt, gust = 0, most = r->ft == 0 ? GROUND_KT : ALOFT_KT, vrb;
    gm_str o;
    gm_str_init(&o, out, cap);
    for (c = 0; c < COLS; c++) {
        some |= changed(r, c);
        empty &= r->text[c][0] == '\0';
        f[c] = r->text[c][0] != '\0' ? r->text[c] : r->now[c]; /* what stands there grey counts, too */
    }
    if (!some || r->sent > 0.0)
        return 0;
    if (empty) { /* it was taken away */
        gm_str_puts(&o, real ? "real" : "off");
        return r->hand;
    }
    kt = number(f[KT], most);
    *bad = KT;
    if (kt < 0 || (kt == 0 && r->text[KT][0] == '\0'))
        return -1;
    if (kt == 0) {
        gm_str_puts(&o, "none");
        return 1;
    }
    vrb = r->ft == 0 && sbxt_ieq(slice_cstr(f[DIR]), "VRB");
    *bad = DIR;
    if (!vrb && (dir = number(f[DIR], 360)) < 0)
        return -1;
    *bad = GUST;
    if (r->text[GUST][0] != '\0') {
        gust = number(r->text[GUST], most);
        if (gust < 0 || (gust > 0 && gust <= kt))
            return -1;
    } else
        gust = gusts(r);
    if (vrb)
        gm_str_puts(&o, "vrb");
    else
        gm_str_zpad(&o, (uint64_t)dir, 3);
    gm_str_putc(&o, '/');
    gm_str_zpad(&o, (uint64_t)kt, 1);
    if (gust > 0) {
        gm_str_putc(&o, 'g');
        gm_str_zpad(&o, (uint64_t)gust, 1);
    }
    return 1;
}

/* The altitude as the command and the row say it. */
static void level(uint32_t ft, int command, char *out, size_t cap)
{
    char z[16];
    if (ft < 18000u) {
        ctl_num(z, sizeof z, ft, 0);
        if (command)
            gw_copy(out, cap, z);
        else
            (void)text_snprintf(out, cap, T(gui_sweatbox_wind_feet), (int)ft);
        return;
    }
    gw_copy(out, cap, command ? "fl" : "FL");
    ctl_num(z, sizeof z, ft / 100u, 3);
    gw_copy(out + 2, cap - 2u, z);
}

/* "wind EIDW " or "wind fl300 " and what follows. */
static void command(const ctl *t, const ctl_wind_row *r, const char *what, char *out, size_t cap)
{
    char at[16];
    gm_str o;
    if (r->ft == 0)
        gw_copy(at, sizeof at, t->wind.icao);
    else
        level(r->ft, 1, at, sizeof at);
    gm_str_init(&o, out, cap);
    gm_str_puts(&o, "wind ");
    gm_str_puts(&o, at);
    gm_str_putc(&o, ' ');
    gm_str_puts(&o, what);
}

/* How many rows are to be sent; < 0: one of them is wrong, and which field has it. */
static int to_send(const ctl *t, int *wrong)
{
    char z[24];
    unsigned i;
    int n = 0, bad;
    for (i = 0; i < t->wind.n; i++) {
        int rc = typed(&t->wind.row[i], t->s->wind_base == V2_SBX_WIND_REAL, z, sizeof z, &bad);
        if (rc < 0) {
            *wrong = id_of(i, bad);
            return -1;
        }
        n += rc;
    }
    return n;
}

/* The ground is one command, all altitudes are another. */
static void set(ctl *t)
{
    char line[SBX_LINE_MAX + 1], z[24], one[48];
    unsigned i;
    int bad;
    gm_str o;
    if (to_send(t, &bad) < 0) {
        sbw_focus(t->w, bad, 1);
        return;
    }
    gm_str_init(&o, line, sizeof line);
    for (i = 0; i < t->wind.n; i++) {
        ctl_wind_row *r = &t->wind.row[i];
        if (typed(r, t->s->wind_base == V2_SBX_WIND_REAL, z, sizeof z, &bad) != 1)
            continue;
        r->sent = t->now;
        command(t, r, z, one, sizeof one);
        if (i == 0)
            ctl_say(t, 0, one);
        else
            gm_str_puts(&o, line[0] == '\0' ? one : one + 4);
    }
    if (line[0] != '\0')
        ctl_say(t, 0, line);
}

/* ---- the panel --------------------------------------------------------------------------------- */

void ctl_wind_open(ctl *t)
{
    take(t);
    if (!ctl_off(t))
        sbw_focus(t->w, id_of(0, DIR), 1);
}

void ctl_wind_esc(ctl *t)
{
    t->wind.n = 0; /* what was typed is gone */
    sbw_focus(t->w, EDIT_CMD, 0);
}

int ctl_wind_keys(ctl *t)
{
    struct nk_context *ctx = t->f->ctx;
    int id = sbw_focused(t->w), at = id - EDIT_WIND, row = at / COLS, col = at % COLS, by = 0, n = (int)t->wind.n;
    if (!mine(id))
        return ctx->input.keyboard.text_len == 0;
    if (ctl_key_taken(ctx, NK_KEY_TAB)) {
        by = ctx->input.keyboard.keys[NK_KEY_SHIFT].down ? -1 : 1;
        do {
            col += by;
            row += col < 0 ? -1 : col >= COLS ? 1 : 0;
            col = (col + COLS) % COLS;
            row = (row + n) % n;
        } while (col == GUST && row > 0);
    } else if (ctl_key_taken(ctx, NK_KEY_DOWN))
        by = 1, row = (row + 1) % n;
    else if (ctl_key_taken(ctx, NK_KEY_UP))
        by = -1, row = (row + n - 1) % n;
    if (by != 0) {
        col = col == GUST && row > 0 ? KT : col;
        t->wind.show = row;
        sbw_focus(t->w, id_of((unsigned)row, col), 1);
    }
    return 1;
}

/* Is the mouse there? Not when it is scrolled out of sight. */
static int on(const ctl *t, struct nk_rect r)
{
    const struct nk_vec2 m = t->f->ctx->input.mouse.pos;
    return gw_in_rect(r, m.x, m.y) && gw_in_rect(nk_window_get_canvas(t->f->ctx)->clip, m.x, m.y);
}

/* What takes the value back, or what is typed: a small cross. */
static void cross(ctl *t, ctl_wind_row *r, const char *name, struct nk_rect c)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    struct nk_style_button b = ctx->style.button;
    int over = t->f->live && on(t, c);
    struct nk_color col = over ? GW_TEXT : GW_FAINT;
    char line[48] = "";
    if (r->hand)
        command(t, r, t->s->wind_base == V2_SBX_WIND_REAL ? "real" : "off", line, sizeof line);
    b.normal = b.active = nk_style_item_color(nk_rgba(0, 0, 0, 0));
    b.hover = nk_style_item_color(nk_rgb(52, 64, 82));
    b.border = 0.0f;
    b.rounding = 4.0f;
    gw_at(ctx, c);
    if (over && line[0] != '\0')
        ctl_tip(t, c, line);
    if (ctl_meant(t, c, name, line, nk_button_label_styled(ctx, &b, ""))) {
        memcpy(r->text, r->was, sizeof r->text);
        r->sent = r->hand ? t->now : 0.0;
        if (r->hand)
            ctl_say(t, 0, line);
    }
    nk_stroke_line(cv, c.x + 6.0f, c.y + 6.0f, c.x + 12.0f, c.y + 12.0f, 1.3f, col);
    nk_stroke_line(cv, c.x + 12.0f, c.y + 6.0f, c.x + 6.0f, c.y + 12.0f, 1.3f, col);
}

/* 1: Enter was pressed in it. */
static int row(ctl *t, unsigned i, float x, float y)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const gui_fonts *f = t->f->f;
    ctl_wind_row *r = &t->wind.row[i];
    char name[16], z[24];
    int c, bad = -1, off = ctl_off(t), enter = 0, some = 0;
    float mid = y + ROW_H / 2.0f;
    if (r->ft == 0)
        gw_copy(name, sizeof name, T(gui_sweatbox_wind_ground));
    else
        level(r->ft, 0, name, sizeof name);
    if (r->hand)
        nk_fill_rect(cv, nk_rect(x - 8.0f, y + 4.0f, 3.0f, ROW_H - 8.0f), 1.0f, GW_OK);
    ctl_text(t, x, mid - f->ui->height / 2.0f, NAME_W - 4.0f, name, f->ui, r->hand ? GW_TEXT : GW_DIM);
    if (typed(r, 1, z, sizeof z, &c) < 0)
        bad = c;
    x += NAME_W;
    for (c = 0; c < (r->ft == 0 ? COLS : GUST); c++) {
        struct nk_rect a = nk_rect(x, y + (ROW_H - FIELD_H) / 2.0f, FIELD_W, FIELD_H);
        int id = id_of(i, c);
        nk_flags fl;
        some |= changed(r, c);
        x += FIELD_W + CTL_GAP;
        if (off) {
            ctl_text(t, a.x + 8.0f, mid - f->ui->height / 2.0f, FIELD_W - 8.0f, r->now[c], f->ui, r->hand ? GW_TEXT : GW_DIM);
            continue;
        }
        gw_at(ctx, a);
        fl = sbw_edit(t->f, id, r->text[c], CTL_WIND_CAP, nk_filter_ascii, c == GUST && gusts(r) == 0 ? "" : r->now[c], (nk_flags)NK_EDIT_FIELD | (nk_flags)NK_EDIT_SIG_ENTER);
        if ((fl & NK_EDIT_ACTIVE) && r->text[c][0] == '\0' && !(c == GUST && gusts(r) == 0))
            ctl_text(t, a.x + 11.0f, mid - f->ui->height / 2.0f, FIELD_W - 11.0f, r->now[c], f->ui, GW_FAINT); /* also while the keyboard is there */
        if (nk_input_is_mouse_pressed(&ctx->input, NK_BUTTON_LEFT) && on(t, a))
            sbw_focus(t->w, id, 1); /* what is typed replaces it */
        if (fl & NK_EDIT_COMMITED) {
            enter = 1;
            sbw_focus(t->w, id, 1);
        }
        if (c == bad)
            nk_stroke_rect(cv, a, 4.0f, 1.0f, GW_WARN);
    }
    if (!off && (r->hand || (some && r->sent <= 0.0)))
        cross(t, r, name, nk_rect(x + (r->ft == 0 ? 0.0f : FIELD_W + CTL_GAP), mid - 9.0f, 18.0f, 18.0f));
    return enter;
}

/* ---- the active runway --------------------------------------------------------------------------- */

#define ENDS 40

static const char *runway_why(int from)
{
    return from == V2_SBX_RUNWAY_HAND ? T(gui_sweatbox_wind_active_hand) : from == V2_SBX_RUNWAY_WIND ? T(gui_sweatbox_wind_active_wind) :
           from == V2_SBX_RUNWAY_TRAFFIC ? T(gui_sweatbox_wind_active_traffic) : T(gui_sweatbox_wind_active_calm);
}

/* It follows the wind, or it is one of these: one of them is lit. Returns how high it is, 0: an older server; draw 0: only that. */
static float runway(ctl *t, float x, float y, float w, int draw)
{
    const gui_fonts *f = t->f->f;
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const char *icao = t->wind.icao;
    uint32_t gen;
    const sbx_apt *apt = sbw_airport(t->w, icao, &gen);
    char names[ENDS][SBX_NAME_MAX + 1], active[SBX_NAME_MAX + 1], z[80];
    const char *one = z;
    int from, i, n = 0, on = -1, was, self, off = ctl_off(t);
    const float y0 = y;
    (void)ctl_in_use(t, icao, &from);
    if (from == 0)
        return 0.0f;
    ctl_active(t, icao, active);
    if (draw)
        ctl_text(t, x, y, w, T(gui_sweatbox_wind_active), f->small, GW_FAINT);
    y += HEAD_H;
    if (off) { /* who only watches reads it */
        if (draw)
            ctl_text(t, x, y, w, active, f->ui, GW_TEXT);
        y += ROW_H;
    } else {
        ctl_runway_ends(apt, names, ENDS, &n);
        for (i = 0; i < n && from == V2_SBX_RUNWAY_HAND; i++)
            on = strcmp(names[i], active) == 0 ? i : on;
        was = on;
        self = from == V2_SBX_RUNWAY_HAND ? -1 : 0;
        if (self == 0)
            (void)text_snprintf(z, sizeof z, T(gui_sweatbox_wind_active_auto_now), active);
        else
            gw_copy(z, sizeof z, T(gui_sweatbox_wind_active_auto));
        if (draw) {
            char line[48];
            gm_str o;
            int hit = ctl_choices(t, x, y, w, &one, 1, &self);
            gm_str_init(&o, line, sizeof line);
            gm_str_puts(&o, "active ");
            gm_str_puts(&o, icao);
            gm_str_putc(&o, ' ');
            (void)ctl_runways(t, x, y + CTL_STEP, w, names, n, &on);
            if (hit || (on != was && on >= 0)) {
                gm_str_puts(&o, hit ? "auto" : names[on]);
                ctl_say(t, 0, line);
            }
        }
        y += CTL_STEP * (float)(1 + (n + ctl_runway_cols(n, w) - 1) / ctl_runway_cols(n, w));
    }
    return y - y0 + gw_lines(cv, f->small, runway_why(from), x, y + 1.0f, w, GW_DIM, draw) + 1.0f + PART_H;
}

/* How old the weather is, or why there is none. */
static void about(const v2_sbx_session *s, int report_min, char *out, size_t cap)
{
    if (s->wind_base == V2_SBX_WIND_NONE)
        gw_copy(out, cap, T(gui_sweatbox_wind_off));
    else if (s->wind_lack == V2_SBX_WIND_NO_SOURCE)
        gw_copy(out, cap, T(gui_sweatbox_wind_no_source));
    else if (s->wind_lack == V2_SBX_WIND_LOST)
        gw_copy(out, cap, T(gui_sweatbox_wind_lost));
    else if (s->wind_lack != 0 || s->forecast_min < 0)
        gw_copy(out, cap, T(gui_sweatbox_wind_coming));
    else if (report_min < 0)
        (void)text_snprintf(out, cap, T(gui_sweatbox_wind_only_forecast), (int)(s->forecast_min + 30) / 60);
    else
        (void)text_snprintf(out, cap, T(gui_sweatbox_wind_ages), (int)(s->forecast_min + 30) / 60, report_min);
}

void ctl_wind_draw(ctl *t)
{
    static const text_ref HEAD[COLS] = {TR(gui_sweatbox_wind_from), TR(gui_sweatbox_wind_speed), TR(gui_sweatbox_wind_gusts)};
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const struct nk_input *in = &ctx->input;
    const gui_fonts *f = t->f->f;
    const struct nk_rect *a = &t->f->area, *u = &t->menu_at;
    ctl_wind *w = &t->wind;
    const v2_sbx_session *s = t->s;
    struct nk_rect r;
    struct nk_vec2 o;
    float list, room, foot, rest, y, wide, bw, said, top;
    char z[160];
    unsigned i, hand = 0;
    int enter = 0, bad, n, off = ctl_off(t);
    take(t);
    for (i = 0; i < w->n; i++)
        hand += w->row[i].hand != 0;
    about(s, air_at(t, w->icao).report_min, z, sizeof z);
    said = gw_lines(cv, f->small, z, 0, 0, CARD_W - 2.0f * PAD, GW_DIM, 0);
    list = (float)(w->n - 1u) * ROW_H;
    top = runway(t, 0.0f, 0.0f, CARD_W - 2.0f * PAD, 0);
    rest = PAD + top + HEAD_H + ROW_H + PART_H + FOOT_H + said + PAD;
    room = a->y + a->h - 8.0f - (u->y + u->h + 4.0f) - rest;
    foot = list <= room ? 0.0f : ctx->style.window.scrollbar_size.y; /* what scrolls has a bar below it, too, that is never seen */
    room = list <= room ? list : (float)(int)(room / ROW_H) * ROW_H;
    r = nk_rect(u->x + CARD_W > a->x + a->w - 6.0f ? a->x + a->w - 6.0f - CARD_W : u->x, u->y + u->h + 4.0f, CARD_W, rest + room);
    ctl_card(cv, r);
    y = r.y + PAD + runway(t, r.x + PAD, r.y + PAD, r.w - 2.0f * PAD, 1);
    if (top > 0.0f)
        nk_stroke_line(cv, r.x + PAD, y - PART_H / 2.0f, r.x + r.w - PAD, y - PART_H / 2.0f, 1.0f, nk_rgb(46, 56, 69));
    y += top > 0.0f ? 2.0f : 0.0f;
    ctl_text(t, r.x + PAD, y, NAME_W, w->icao, f->small, GW_FAINT);
    for (i = 0; i < COLS; i++)
        ctl_text(t, r.x + PAD + NAME_W + (float)i * (FIELD_W + CTL_GAP) + 1.0f, y, FIELD_W, text_get(text_lang_now, HEAD[i]), f->small, GW_FAINT);
    y += HEAD_H;
    enter |= row(t, 0, r.x + PAD, y);
    y += ROW_H + PART_H;
    nk_stroke_line(cv, r.x + PAD, y - PART_H / 2.0f, r.x + r.w - PAD, y - PART_H / 2.0f, 1.0f, nk_rgb(46, 56, 69));
    if (w->show > 0) { /* the field that the keys went to comes into view */
        float at = (float)(w->show - 1) * ROW_H;
        w->y = at < (float)w->y ? (nk_uint)at : at + ROW_H > (float)w->y + room ? (nk_uint)(at + ROW_H - room) : w->y;
    }
    w->show = 0;
    if (room > 0.0f && ctl_scroll_begin(t, "wind", nk_rect(r.x + 2.0f, y, r.w - 4.0f, room + foot), &w->x, &w->y, list + foot, nk_rgb(26, 33, 43), &o, &wide)) {
        for (i = 1; i < w->n; i++)
            enter |= row(t, i, o.x + PAD - 2.0f, o.y + (float)(i - 1u) * ROW_H);
        ctl_scroll_end(t);
    }
    y += room + 10.0f;
    bw = (r.w - 2.0f * PAD - 2.0f * CTL_GAP) / 3.0f;
    n = to_send(t, &bad);
    if (ctl_button(t, nk_rect(r.x + PAD, y, bw, 28.0f), T(gui_sweatbox_wind_set), "",
                   LOOK_STAYS | (off ? off : n < 0 ? LOOK_WHY(OFF_WIND) : n == 0 ? LOOK_WHY(OFF_VALUE) : SCT_FIRST)) || (enter && !off))
        set(t);
    if (ctl_button(t, nk_rect(r.x + PAD + bw + CTL_GAP, y, bw, 28.0f), T(gui_sweatbox_wind_real), "wind real",
                   LOOK_STAYS | LOOK_QUIET | (off ? off : s->wind_base == V2_SBX_WIND_REAL && hand == 0 ? SCT_ON : SCT_PLAIN))) {
        w->n = 0;
        ctl_say(t, 0, "wind real");
    }
    if (ctl_button(t, nk_rect(r.x + PAD + 2.0f * (bw + CTL_GAP), y, bw, 28.0f), T(gui_sweatbox_wind_none), "wind none",
                   LOOK_STAYS | LOOK_QUIET | (off ? off : s->wind_base == V2_SBX_WIND_NONE && hand == 0 ? SCT_ON : SCT_PLAIN))) {
        w->n = 0;
        ctl_say(t, 0, "wind none");
    }
    y += 28.0f + 9.0f;
    (void)gw_lines(cv, f->small, z, r.x + PAD, y, r.w - 2.0f * PAD, GW_DIM, 1);
    if (nk_input_is_mouse_pressed(in, NK_BUTTON_LEFT) && !gw_in_rect(r, in->mouse.pos.x, in->mouse.pos.y))
        t->menu = MENU_SHUT; /* what was typed is still there when it opens again */
}

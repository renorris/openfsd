/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab's desk: sessions, the server's files, settings and all
 * commands; and what is shown when there is nothing to steer. See ui_sbxctl.h. */
#include "gui/ui_sbxctl.h"
#include "gui/ui_sbxnav.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/air.h"
#include "sweatbox/cmd.h"
#include "sweatbox/native.h"

#define NAV_W DESK_NAV_W  /* at least; as the next ones, wider where a language has longer words */
#define ROW_H CTL_ROW_H    /* a session or a file, a name to fill in; and the button beside each: CTL_GAP between all of them */
#define BUTTON_W 88.0f
#define PAGE_W 760.0f      /* the widest a page gets, in the middle of its place */
#define PAGE_SIDE 24.0f    /* at least so much is free at both sides of it: a scroll bar is there, too */
#define FEW 4               /* on the first page; the others have a page of their own */
#define TILE_H 46.0f       /* a session or a file there, in two lines */

static const struct nk_color C_NONE = {0, 0, 0, 0};
static const struct nk_color C_GREY = {74, 84, 98, 255};

static const struct {
    int desk, kind, wait;
    const char *name, *command; /* words of the commands */
    text_ref title, text, start, none;
} FILES[2] = {
    {DESK_SCENARIOS, V2_SBX_F_SCENARIO, WAIT_SCENARIO, "scenario", "scenario ", TR(gui_sweatbox_desk_nav_scenarios), TR(gui_sweatbox_desk_scenarios_text),
     TR(gui_sweatbox_desk_scenarios_text_start), TR(gui_sweatbox_desk_scenarios_none)},
    {DESK_SAVED, V2_SBX_F_SAVED, WAIT_SAVED, "saved", "resume ", TR(gui_sweatbox_desk_nav_saved), TR(gui_sweatbox_desk_saved_text), TR(gui_sweatbox_desk_saved_text),
     TR(gui_sweatbox_desk_saved_none)},
};
enum { K_SCENARIO = 0, K_SAVED };

static ctl_sent *expect(ctl *t, uint32_t cmd, int why, int file, const char *name)
{
    ctl_sent *s = &t->sent[t->sent_at];
    t->sent_at = (t->sent_at + 1) % SENT_MAX;
    memset(s, 0, sizeof *s);
    s->cmd = cmd;
    s->why = why;
    s->file = file;
    s->at = t->now;
    gw_copy(s->line, sizeof s->line, name);
    return s;
}

void ctl_expect_use(ctl *t, uint32_t cmd, int file, const char *name) { (void)expect(t, cmd, FOR_USE, file, name); }

static void say2(ctl *t, const char *a, const char *b)
{
    char line[V2_SBX_LINE_MAX + 1];
    gm_str s;
    gm_str_init(&s, line, sizeof line);
    gm_str_puts(&s, a);
    gm_str_puts(&s, b);
    ctl_say(t, 0, line);
}

void ctl_desk_go(ctl *t, int page)
{
    t->desk = page;
    t->desk_y = 0;
}

int ctl_desk_esc(ctl *t)
{
    if (t->desk == DESK_SHUT || t->s == NULL)
        return 0;
    if (t->toast_on)
        t->toast_on = 0;
    else if (sbw_focused(t->w) == EDIT_FIND_CMD ? t->cmd_find[0] != '\0' : sbw_focused(t->w) > EDIT_CMD) {
        t->cmd_find[0] = '\0';
        sbw_focus(t->w, 0, 0);
    } else
        ctl_desk_go(t, DESK_SHUT);
    return 1;
}

nk_flags ctl_find(ctl *t, struct nk_rect r, int id, char *text, int cap, const char *hint, nk_flags flags)
{
    nk_flags fl;
    gw_at(t->f->ctx, r);
    fl = sbw_edit(t->f, id, text, cap, nk_filter_default, "", (nk_flags)NK_EDIT_FIELD | flags);
    if (text[0] == '\0')
        ctl_text(t, r.x + 14.0f, r.y + (r.h - t->f->f->ui->height) / 2.0f, r.w - 20.0f, hint, t->f->f->ui, GW_FAINT);
    return fl;
}

/* ---- files ----------------------------------------------------------------------------------- */

/* The session gets a file of the server, or begins with it; what follows is on the map. It brings its aircraft: what to know about them is
 * beside the map, not the form for more. */
static void use_file(ctl *t, int k, const char *name)
{
    t->first_at[0] = '\0';
    t->side = SIDE_AIRCRAFT;
    ctl_select(t, 0, 0);
    t->starting = t->s == NULL;
    say2(t, FILES[k].command, name);
    if (t->s != NULL) /* else the page stays, with what was pressed, until the session is here */
        ctl_desk_go(t, DESK_SHUT);
}

static const v2_sbx_file *file_of(const ctl *t, int kind, const char *name)
{
    size_t i;
    for (i = 0; i < t->v->nfiles; i++)
        if (t->v->files[i].kind == kind && strcmp(t->v->files[i].name, name) == 0)
            return &t->v->files[i];
    return NULL;
}

static void put_file(ctl *t)
{
    uint32_t n;
    if (t->up_text == NULL)
        return;
    n = sbw_upload(t->w, t->up_kind, t->up_name, t->up_text, t->up_n);
    free(t->up_text);
    t->up_text = NULL;
    if (n == 0)
        return;
    t->up_cmd = n;
    (void)expect(t, n, FOR_USE, t->up_kind, t->up_name);
}

static void replace_it(void *ud, int answer)
{
    ctl *t = ud;
    if (answer >= 0 && !t->up_mine)
        answer++; /* there it was not offered */
    if (answer == 0)
        put_file(t);
    else if (answer == 1) { /* beside it, under a name that is free */
        char base[V2_SBX_FILENAME_MAX + 1];
        int i;
        gw_copy(base, sizeof base - 4u, t->up_name);
        for (i = 2; i < 100; i++) {
            gm_str s;
            gm_str_init(&s, t->up_name, sizeof t->up_name);
            gm_str_puts(&s, base);
            gm_str_putc(&s, ' ');
            gm_str_zpad(&s, (uint64_t)i, 1);
            if (file_of(t, t->up_kind, t->up_name) == NULL)
                break;
        }
        put_file(t);
    } else {
        free(t->up_text);
        t->up_text = NULL;
    }
}

static void picked(void *ud, const char *path)
{
    ctl *t = ud;
    const v2_sbx_file *old;
    sbx_format f;
    buf b;
    if (path == NULL)
        return;
    buf_init(&b, SBX_FILE_MAX);
    if (sbw_load(t->w, path, &b) != 0) {
        buf_free(&b);
        return;
    }
    f = sbx_format_of(slice_make(b.p, b.len));
    if (f != SBX_FMT_SCENARIO && f != SBX_FMT_AIR) {
        sbw_say(t->w, SBW_ERROR, T(gui_sweatbox_desk_not_scenario));
        buf_free(&b);
        return;
    }
    free(t->up_text);
    t->up_text = malloc(b.len + 1u);
    if (t->up_text != NULL) {
        memcpy(t->up_text, b.p, b.len);
        t->up_n = b.len;
    }
    buf_free(&b);
    if (t->up_text == NULL) {
        sbw_say(t->w, SBW_ERROR, T(gui_sweatbox_desk_no_memory));
        return;
    }
    sct_file_name(path, t->up_name, sizeof t->up_name);
    old = file_of(t, t->up_kind, t->up_name);
    if (old != NULL) {
        sbw_question q;
        char z[400];
        int i;
        (void)text_snprintf(z, sizeof z, old->mine ? T(gui_sweatbox_desk_exists_mine) : T(gui_sweatbox_desk_exists_other), t->up_name);
        memset(&q, 0, sizeof q);
        q.title = old->mine ? T(gui_sweatbox_desk_exists_replace_title) : T(gui_sweatbox_desk_exists_keep_title);
        q.text = z;
        i = 0;
        if (old->mine)
            q.answer[i++] = T(gui_sweatbox_desk_exists_replace);
        q.answer[i++] = T(gui_sweatbox_desk_exists_keep);
        q.answer[i] = T(gui_sweatbox_desk_exists_cancel);
        t->up_mine = old->mine;
        q.danger = -1;
        q.done = replace_it;
        q.ud = t;
        sbw_ask(t->w, &q);
        return;
    }
    put_file(t);
}

static void remove_it(void *ud, int answer)
{
    ctl *t = ud;
    if (answer == 0)
        say2(t, t->rm_line, "");
}

static void ask_remove(ctl *t, const char *word, const char *name)
{
    sbw_question q;
    char z[320];
    gm_str s;
    gm_str_init(&s, t->rm_line, sizeof t->rm_line);
    gm_str_puts(&s, "rm ");
    gm_str_puts(&s, word);
    gm_str_putc(&s, ' ');
    gm_str_puts(&s, name);
    (void)text_snprintf(z, sizeof z, T(gui_sweatbox_desk_remove_text), name);
    memset(&q, 0, sizeof q);
    q.title = T(gui_sweatbox_desk_remove_title);
    q.text = z;
    q.answer[0] = T(gui_sweatbox_desk_remove_yes);
    q.answer[1] = T(gui_sweatbox_desk_remove_no);
    q.danger = 0;
    q.done = remove_it;
    q.ud = t;
    sbw_ask(t->w, &q);
}

/* A file that was asked for is there, or one that was sent is stored. */
void ctl_fetched(ctl *t, const ctl_sent *s)
{
    char *data = NULL;
    size_t n = 0;
    if (s->why == FOR_USE) { /* stored: now it is loaded */
        t->up_cmd = 0;
        if (s->file == V2_SBX_F_NAVDATA)
            say2(t, "navdata ", s->line);
        else
            use_file(t, K_SCENARIO, s->line);
        return;
    }
    if (!sbw_take(t->w, s->cmd, &data, &n))
        return;
    if (s->why == FOR_EDIT) { /* ctl_edit opens it */
        free(t->edit_text);
        t->edit_text = data;
        t->edit_n = n;
        t->edit_file = s->file;
        gw_copy(t->edit_name, sizeof t->edit_name, s->line);
        return;
    }
    if (s->why == FOR_BRIEFING) {
        sbx_air a;
        int bad;
        sbx_air_init(&a);
        free(t->brief);
        t->brief = NULL;
        t->brief_open = 0;
        bad = sbx_scenario_read(slice_make(data, n), &a, NULL, NULL);
        (void)sba_air_runway(&a, 'V', t->air_to[0]);
        (void)sba_air_runway(&a, 'I', t->air_to[1]);
        t->air_session = t->s != NULL ? t->s->id : 0;
        if (!bad && a.briefing != NULL && a.briefing[0] != '\0') {
            size_t k = strlen(a.briefing) + 1u;
            gw_copy(t->brief_title, sizeof t->brief_title, a.title[0] ? a.title : s->line);
            t->brief = malloc(k);
            if (t->brief != NULL) {
                memcpy(t->brief, a.briefing, k);
                t->brief_open = 1;
                t->brief_y = 0;
                t->side = SIDE_AIRCRAFT;
            }
        }
        sbx_air_free(&a);
    }
    free(data);
}

void ctl_edit(ctl *t)
{
    char *data = t->edit_text;
    if (data == NULL)
        return;
    t->edit_text = NULL;
    sbw_open_text(t->w, t->edit_file == V2_SBX_F_AIRPORT ? SBW_AIRPORT : SBW_SCENARIO, t->edit_name,
                  slice_make(data, t->edit_n));
    free(data);
}

void ctl_date(char *out, size_t cap, uint64_t sec)
{
    uint64_t d = sec / 86400u + 719468u, era = d / 146097u, doe = d % 146097u,
             yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u, doy = doe - (365u * yoe + yoe / 4u - yoe / 100u),
             mp = (5u * doy + 2u) / 153u, day = doy - (153u * mp + 2u) / 5u + 1u, month = mp < 10u ? mp + 3u : mp - 9u,
             year = yoe + era * 400u + (month <= 2u ? 1u : 0u);
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_zpad(&s, year, 4);
    gm_str_putc(&s, '-');
    gm_str_zpad(&s, month, 2);
    gm_str_putc(&s, '-');
    gm_str_zpad(&s, day, 2);
}

/* ---- the pages ------------------------------------------------------------------------------- */

static void row_back(ctl *t, struct nk_rect r, int on)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    int over = t->f->live && gw_in_rect(r, t->f->ctx->input.mouse.pos.x, t->f->ctx->input.mouse.pos.y);
    nk_fill_rect(cv, r, 5.0f, on ? nk_rgb(28, 44, 66) : over ? nk_rgb(27, 34, 44) : GW_CARD);
}

/* A place that is pressed, its text drawn over it. */
static int flat(ctl *t, struct nk_rect r, struct nk_color fill, struct nk_color over)
{
    struct nk_style_button b = t->f->ctx->style.button;
    b.normal = nk_style_item_color(fill);
    b.hover = b.active = nk_style_item_color(over);
    b.border = 0.0f;
    b.rounding = 5.0f;
    gw_at(t->f->ctx, r);
    return nk_button_label_styled(t->f->ctx, &b, "");
}

void ctl_heading(ctl *t, float x, float *y, float w, const char *title, const char *text)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    gw_text(cv, x, *y, title, t->f->f->title, GW_TEXT);
    *y += 28.0f;
    if (text != NULL)
        *y += gw_lines(cv, t->f->f->ui, text, x, *y, w, GW_DIM, 1);
    *y += 14.0f;
}

void ctl_section(ctl *t, float x, float *y, float w, const char *name, int all, int page)
{
    char z[80];
    gw_text(nk_window_get_canvas(t->f->ctx), x, *y + 5.0f, name, t->f->f->bold, GW_DIM);
    if (all > 0) {
        float bw;
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_desk_all), all);
        bw = gw_text_w(t->f->f->ui, z) + 20.0f;
        gw_at(t->f->ctx, nk_rect(x + w - bw + 10.0f, *y, bw, 26.0f)); /* its words end with the rows */
        if (gw_button_flat(t->f->ctx, z, GW_ACCENT))
            ctl_desk_go(t, page);
    }
    *y += 30.0f;
}

float ctl_fit(const ctl *t, const char *label, int asks, float least)
{
    float w = (float)(int)(gw_text_w(t->f->f->ui, label) + (asks ? 12.0f : 0.0f) + 24.0f);
    return w > least ? w : least;
}

float ctl_row_button_w(const ctl *t)
{
    static const text_ref label[] = {TR(gui_sweatbox_desk_start), TR(gui_sweatbox_desk_use), TR(gui_sweatbox_desk_saved_go_on),
                                     TR(gui_sweatbox_desk_sessions_join), TR(gui_sweatbox_desk_sessions_new), TR(gui_sweatbox_desk_saved_save),
                                     TR(gui_sweatbox_navdata_off), TR(gui_sweatbox_navdata_stop)};
    float w = ctl_fit(t, T(gui_sweatbox_desk_from_file), 1, ctl_fit(t, T(gui_sweatbox_navdata_choose), 1, BUTTON_W));
    size_t i;
    for (i = 0; i < sizeof label / sizeof label[0]; i++)
        w = ctl_fit(t, text_get(text_lang_now, label[i]), 0, w);
    return w;
}

/* A field and its button in a row of their own: as wide as the rows of a list, the button as theirs. The place of the button. */
static struct nk_rect beside_field(const ctl *t, float x, float y, float w, struct nk_rect *edit)
{
    float bw = ctl_row_button_w(t);
    *edit = nk_rect(x, y, w - bw - CTL_GAP, ROW_H);
    return nk_rect(x + w - bw, y, bw, ROW_H);
}

int ctl_over_row(const ctl *t, float x, float y, float w)
{
    return t->f->live && gw_in_rect(nk_rect(x, y, w, ROW_H), t->f->ctx->input.mouse.pos.x, t->f->ctx->input.mouse.pos.y);
}

int ctl_entry(ctl *t, float x, float *y, float w, const ctl_item *r)
{
    const gui_fonts *f = t->f->f;
    float bw = r->button_w > 0.0f ? r->button_w : ctl_row_button_w(t), beside = w - bw - CTL_GAP, wide = r->button != NULL ? beside : w,
          nw = r->name_w > 0.0f ? r->name_w : w * 0.36f, right = x + (r->used ? beside : wide) - GW_EDGE;
    int hit;
    if (ctl_over_row(t, x, *y, w))
        right -= r->more;
    row_back(t, nk_rect(x, *y, wide, ROW_H), r->on || r->used);
    ctl_text(t, x + GW_EDGE, *y + 8.0f, fminf(nw - 20.0f, right - x - GW_EDGE), r->name, f->ui, GW_TEXT);
    ctl_text(t, x + GW_EDGE + nw, *y + 9.0f, right - x - GW_EDGE - nw, r->facts, f->small, r->tint != NULL ? *r->tint : GW_DIM);
    if (r->used) {
        float tw = gw_text_w(f->small, T(gui_sweatbox_desk_in_use));
        ctl_text(t, x + w - bw + (tw < bw ? (bw - tw) / 2.0f : 0.0f), *y + 9.0f, bw, T(gui_sweatbox_desk_in_use), f->small, GW_OK);
    }
    hit = r->button != NULL && ctl_button(t, nk_rect(x + w - bw, *y, bw, ROW_H), r->button, "", r->look);
    *y += ROW_H + CTL_GAP;
    return hit;
}

static void fact(gm_str *s, const char *z)
{
    if (z[0] == '\0')
        return;
    gm_str_puts(s, s->n > 0 ? "   " : "");
    gm_str_puts(s, z);
}

/* ---- files of the server ---- */

static void ask_file(ctl *t, int k)
{
    filebox_ask a;
    memset(&a, 0, sizeof a);
    t->up_kind = FILES[k].kind;
    a.title = T(gui_sweatbox_desk_scenarios_open);
    a.what = T(gui_sweatbox_desk_scenarios_files);
    a.exts = SBW_EXT_SCENARIO;
    a.done = picked;
    a.ud = t;
    sbw_file(t->w, &a);
}

/* The button that takes a file from this computer, and how far that is: in the row of the page's title, whose y it gets, at its other end. */
static void from_file(ctl *t, float x, float y, float w, int k, int look)
{
    size_t done, all;
    char z[200];
    float bw = ctl_row_button_w(t);
    if (ctl_button(t, nk_rect(x + w - bw, y - 5.0f, bw, ROW_H), T(gui_sweatbox_desk_from_file), "", LOOK_ASK | look))
        ask_file(t, k);
    if (t->up_cmd != 0 && sbxc_progress(sbw_box(t->w), t->up_cmd, &done, &all) && all > 0) {
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_desk_sending), t->up_name, (int)(done * 100u / all));
        ctl_text_right(t, x + w - bw - 10.0f, y + 4.0f, z, t->f->f->small, GW_TEXT);
    }
}

static int count_of(const ctl *t, int k)
{
    size_t i;
    int n = 0;
    for (i = 0; i < t->v->nfiles; i++)
        n += t->v->files[i].kind == FILES[k].kind;
    return n;
}

/* What there is to know about a file, in a line. */
static void facts_of_file(const v2_sbx_file *e, int k, int full, char *out, size_t cap)
{
    char q[80];
    gm_str s;
    gm_str_init(&s, out, cap);
    out[0] = '\0';
    if (strcmp(e->icao, e->name) != 0)
        fact(&s, e->icao);
    (void)text_snprintf(q, sizeof q, TN(gui_sweatbox_desk_aircraft, e->aircraft), (int)e->aircraft);
    fact(&s, q);
    if (full || k == K_SAVED) {
        ctl_date(q, sizeof q, e->changed);
        fact(&s, q);
    }
    if (full && e->owner[0]) {
        (void)text_snprintf(q, sizeof q, T(gui_sweatbox_desk_by), e->owner);
        fact(&s, q);
    }
}

/* The files of a kind, with who stored them, and what else can be done with them while the mouse is there. */
static void files(ctl *t, float x, float *y, float w, int k)
{
    int off = ctl_off_net(t), use_off = ctl_off_load(t) ? ctl_off_load(t) : k == K_SAVED || t->s == NULL || t->s->mine ? 0 : LOOK_WHY(OFF_WATCH), n = 0;
    size_t i;
    for (i = 0; i < t->v->nfiles; i++) {
        const v2_sbx_file *e = &t->v->files[i];
        float top = *y, dw = ctl_fit(t, T(gui_sweatbox_desk_delete), 0, ctl_fit(t, T(gui_sweatbox_desk_edit), 0, 64.0f)),
              dx = x + w - ctl_row_button_w(t) - CTL_GAP - dw; /* they lie over the end of its row */
        const int loads = ctl_waits_for(t, FILES[k].wait, e->name), fetched = ctl_fetches(t, e->kind, e->name);
        ctl_item r;
        char z[300];
        if (e->kind != FILES[k].kind)
            continue;
        facts_of_file(e, k, 1, z, sizeof z);
        if (loads || fetched)
            gw_copy(z, sizeof z, loads ? T(gui_sweatbox_wait_row) : T(gui_sweatbox_wait_edit));
        memset(&r, 0, sizeof r);
        r.name = e->name;
        r.facts = z;
        r.button = k == K_SAVED ? T(gui_sweatbox_desk_saved_go_on) : t->s == NULL ? T(gui_sweatbox_desk_start) : T(gui_sweatbox_desk_use);
        r.look = loads ? LOOK_WAIT : use_off ? use_off : t->s == NULL && n == 0 ? SCT_FIRST : SCT_PLAIN;
        r.more = 2.0f * (dw + CTL_GAP);
        if (ctl_entry(t, x, y, w, &r)) {
            char name[V2_SBX_FILENAME_MAX + 1];
            gw_copy(name, sizeof name, e->name);
            use_file(t, k, name);
            return;
        }
        n++;
        if (fetched)
            (void)ctl_button(t, nk_rect(dx - CTL_GAP - dw, top, dw, ROW_H), "", "", LOOK_WAIT);
        if (!ctl_over_row(t, x, top, w))
            continue;
        if (k != K_SAVED && !fetched && ctl_button(t, nk_rect(dx - CTL_GAP - dw, top, dw, ROW_H), T(gui_sweatbox_desk_edit), "", SCT_PLAIN | off))
            (void)ctl_send(t, 0, "", FOR_EDIT, e->kind, e->name);
        if (ctl_button(t, nk_rect(dx, top, dw, ROW_H), T(gui_sweatbox_desk_delete), "",
                       LOOK_DANGER | (off ? off : e->mine ? 0 : LOOK_WHY(OFF_OWNER))))
            ask_remove(t, FILES[k].name, e->name);
    }
}

static float page_files(ctl *t, float x, float y, float w, int k)
{
    float y0 = y;
    int any = count_of(t, k) > 0, off = ctl_off_net(t);
    const char *none = k == K_SAVED && t->s == NULL ? T(gui_sweatbox_desk_saved_none_start) : text_get(text_lang_now, FILES[k].none);
    if (k != K_SAVED)
        from_file(t, x, y, w, k, off ? off : t->s != NULL && !t->s->mine ? LOOK_WHY(OFF_WATCH) : any ? SCT_PLAIN : SCT_FIRST);
    ctl_heading(t, x, &y, w, text_get(text_lang_now, FILES[k].title), any ? text_get(text_lang_now, t->s == NULL ? FILES[k].start : FILES[k].text) : none);
    if (k == K_SAVED && t->s != NULL) {
        struct nk_rect edit, save = beside_field(t, x, y, w, &edit);
        int why = ctl_off(t) ? ctl_off(t) : t->save_name[0] == '\0' ? LOOK_WHY(OFF_NAME)
                  : !v2_sbx_filename_ok(slice_cstr(t->save_name)) ? LOOK_WHY(OFF_BAD_NAME) : 0;
        nk_flags fl;
        gw_at(t->f->ctx, edit);
        fl = sbw_edit(t->f, EDIT_SAVE_NAME, t->save_name, (int)sizeof t->save_name, nk_filter_default, T(gui_sweatbox_desk_saved_name),
                      (nk_flags)NK_EDIT_FIELD | (nk_flags)NK_EDIT_SIG_ENTER);
        if (ctl_button(t, save, T(gui_sweatbox_desk_saved_save), "", why ? why : SCT_FIRST) ||
            ((fl & NK_EDIT_COMMITED) && !why)) {
            say2(t, "save ", t->save_name);
            t->save_name[0] = '\0';
        }
        y += 44.0f;
    }
    files(t, x, &y, w, k);
    return y - y0;
}

/* ---- sessions ---- */

static void facts_of(const v2_sbx_session *e, char *out, size_t cap)
{
    char q[80];
    gm_str s;
    gm_str_init(&s, out, cap);
    out[0] = '\0';
    if (strchr(e->airports, ' ') != NULL)
        fact(&s, e->airports);
    else if (strcmp(e->icao, e->name) != 0) /* a session is called after its airport until somebody names it */
        fact(&s, e->icao[0] ? e->icao : T(gui_sweatbox_control_no_airport));
    (void)text_snprintf(q, sizeof q, TN(gui_sweatbox_desk_aircraft, e->aircraft), (int)e->aircraft);
    fact(&s, q);
    ctl_time(q, sizeof q, e->elapsed_s);
    fact(&s, q);
    if (e->paused)
        fact(&s, T(gui_sweatbox_desk_sessions_paused));
    fact(&s, e->operators[0] ? e->operators : e->owner);
}

static void join(ctl *t, const v2_sbx_session *e)
{
    char line[24];
    gm_str s;
    gm_str_init(&s, line, sizeof line);
    gm_str_puts(&s, "join ");
    gm_str_u64(&s, e->id);
    t->starting = 0;
    t->first_at[0] = '\0';
    ctl_say(t, 0, line);
    if (t->s != NULL)
        ctl_desk_go(t, DESK_SHUT);
}

static int joins(const ctl *t, const v2_sbx_session *e)
{
    char id[12];
    ctl_num(id, sizeof id, (long long)e->id, 0);
    return ctl_waits_for(t, WAIT_JOIN, id);
}

static void others(ctl *t, float x, float *y, float w)
{
    size_t i;
    int off = ctl_off_load(t);
    char z[400];
    for (i = 0; i < t->v->nsessions; i++) {
        const v2_sbx_session *e = &t->v->sessions[i];
        ctl_item r;
        if (e->id == t->v->current)
            continue;
        facts_of(e, z, sizeof z);
        memset(&r, 0, sizeof r);
        r.name = e->name;
        r.facts = z;
        r.button = T(gui_sweatbox_desk_sessions_join);
        r.look = joins(t, e) ? LOOK_WAIT : off;
        if (ctl_entry(t, x, y, w, &r)) {
            join(t, e);
            return;
        }
    }
}

static void new_session(ctl *t, float x, float *y, float w)
{
    int off = ctl_off_load(t);
    struct nk_rect edit, open = beside_field(t, x, *y, w, &edit);
    gw_at(t->f->ctx, edit);
    if ((sbw_edit(t->f, EDIT_NEW_NAME, t->new_name, (int)sizeof t->new_name, nk_filter_default, T(gui_sweatbox_desk_sessions_name),
                  (nk_flags)NK_EDIT_FIELD | (nk_flags)NK_EDIT_SIG_ENTER) & NK_EDIT_COMMITED) != 0 ||
        ctl_button(t, open, T(gui_sweatbox_desk_sessions_new), "", SCT_PLAIN | off)) {
        t->starting = 0;
        say2(t, t->new_name[0] ? "open " : "open", t->new_name);
        t->new_name[0] = '\0';
    }
    *y += 44.0f;
}

/* A session or a file on the first page, half as wide as that: its name, the facts below it, and the button. 1: it was pressed. */
static int tile(ctl *t, float x, float *y, float w, const char *name, const char *facts, const char *button, int look)
{
    const gui_fonts *f = t->f->f;
    const float bw = ctl_fit(t, T(gui_sweatbox_desk_saved_go_on), 0, ctl_fit(t, T(gui_sweatbox_desk_start), 0, ctl_fit(t, T(gui_sweatbox_desk_sessions_join), 0, 72.0f)));
    const struct nk_rect r = nk_rect(x, *y, w, TILE_H);
    row_back(t, r, 0);
    ctl_text(t, x + GW_EDGE, *y + 6.0f, w - bw - 3.0f * GW_EDGE, name, f->ui, GW_TEXT);
    ctl_text(t, x + GW_EDGE, *y + 25.0f, w - bw - 3.0f * GW_EDGE, facts, f->small, GW_DIM);
    *y += TILE_H + CTL_GAP;
    return ctl_button(t, nk_rect(x + w - bw - 9.0f, r.y + 9.0f, bw, TILE_H - 18.0f), button, "", look);
}

/* One of the parts below the field: what runs, the scenarios, what was saved. Nothing is drawn of one without entries. */
static void start_part(ctl *t, int k, float x, float *y, float w)
{
    const int off = ctl_off_load(t), all = k < 0 ? (int)t->v->nsessions : count_of(t, k), most = k < 0 ? all : FEW;
    int n = 0;
    size_t i;
    char z[400];
    if (all == 0)
        return;
    ctl_section(t, x, y, w, k < 0 ? T(gui_sweatbox_desk_sessions_running) : text_get(text_lang_now, FILES[k].title), all > most ? all : 0, k < 0 ? 0 : FILES[k].desk);
    for (i = 0; k < 0 && i < t->v->nsessions; i++) {
        const int waits = joins(t, &t->v->sessions[i]);
        facts_of(&t->v->sessions[i], z, sizeof z);
        if (tile(t, x, y, w, t->v->sessions[i].name, waits ? T(gui_sweatbox_wait_join) : z, T(gui_sweatbox_desk_sessions_join), waits ? LOOK_WAIT : SCT_PLAIN | off)) {
            join(t, &t->v->sessions[i]);
            return;
        }
    }
    for (i = 0; k >= 0 && i < t->v->nfiles && n < most; i++) {
        const v2_sbx_file *e = &t->v->files[i];
        char name[V2_SBX_FILENAME_MAX + 1];
        int waits;
        if (e->kind != FILES[k].kind)
            continue;
        n++;
        facts_of_file(e, k, 0, z, sizeof z);
        gw_copy(name, sizeof name, e->name);
        waits = ctl_waits_for(t, FILES[k].wait, name);
        if (tile(t, x, y, w, name, waits ? T(gui_sweatbox_wait_row) : z, k == K_SAVED ? T(gui_sweatbox_desk_saved_go_on) : T(gui_sweatbox_desk_start),
                 waits ? LOOK_WAIT : SCT_PLAIN | off)) {
            use_file(t, k, name);
            return;
        }
    }
    *y += 14.0f;
}

/* The first page: an airport and Enter. Below that, in two halves, what runs already and what was prepared. */
static float page_start(ctl *t, float x, float y, float w)
{
    const float y0 = y, half = (w - 2.0f * GW_EDGE) / 2.0f;
    const int left = t->v->nsessions > 0 ? -1 : count_of(t, K_SCENARIO) > 0 ? K_SCENARIO : K_SAVED;
    const struct nk_input *in = &t->f->ctx->input;
    struct nk_rect at;
    float l, r;
    int k;
    gw_mute m;
    m.used = 0;
    gw_text(nk_window_get_canvas(t->f->ctx), x, y, T(gui_sweatbox_place_start_title), t->f->f->title, GW_TEXT);
    y += 38.0f;
    at = ctl_start_field(t, x, &y, w);
    l = r = y = y + 26.0f;
    if (ctl_start_listed(t) && gw_in_rect(nk_rect(at.x, at.y, at.w, 260.0f), in->mouse.pos.x, in->mouse.pos.y))
        gw_mute_begin(t->f->ctx, &m, 0); /* the airports found hang over that */
    if (t->desk == DESK_SESSIONS)
        start_part(t, left, x, &l, half);
    for (k = K_SCENARIO; k <= K_SAVED && t->desk == DESK_SESSIONS; k++)
        if (k > left)
            start_part(t, k, x + w - half, &r, half);
    gw_mute_end(t->f->ctx, &m);
    if (t->desk == DESK_SESSIONS)
        ctl_start_list(t, at);
    y = NK_MAX(NK_MAX(l, r), at.y + 280.0f);
    return y - y0;
}

static void delete_all(void *ud, int answer)
{
    if (answer == 0)
        ctl_say(ud, 0, "delall");
}

void ctl_close_session(void *ud, int answer)
{
    if (answer == 0)
        ctl_say(ud, 0, "close");
}

static void ask(ctl *t, const char *title, const char *text, const char *yes, const char *no, void (*done)(void *ud, int answer))
{
    sbw_question q;
    memset(&q, 0, sizeof q);
    q.title = title;
    q.text = text;
    q.answer[0] = yes;
    q.answer[1] = no;
    q.danger = 0;
    q.done = done;
    q.ud = t;
    sbw_ask(t->w, &q);
}

static float page_sessions(ctl *t, float x, float y, float w)
{
    float y0 = y, each;
    struct nk_rect b;
    ctl_item r;
    int off = ctl_off_net(t), can = ctl_off(t), n;
    char z[400];
    if (t->s == NULL)
        return page_start(t, x, y, w);
    ctl_heading(t, x, &y, w, T(gui_sweatbox_desk_nav_sessions), NULL);
    ctl_section(t, x, &y, w, T(gui_sweatbox_desk_sessions_this), 0, 0);
    facts_of(t->s, z, sizeof z);
    if (t->s->arrivals > 0 || t->s->departures > 0) {
        char q[80], all[sizeof z];
        gm_str s;
        gw_copy(all, sizeof all, z);
        gm_str_init(&s, z, sizeof z);
        gm_str_puts(&s, all);
        (void)text_snprintf(q, sizeof q, TN(gui_sweatbox_control_arrivals, t->s->arrivals), (int)t->s->arrivals);
        fact(&s, q);
        (void)text_snprintf(q, sizeof q, TN(gui_sweatbox_control_departures, t->s->departures), (int)t->s->departures);
        fact(&s, q);
    }
    memset(&r, 0, sizeof r);
    r.name = t->s->name;
    r.facts = z;
    r.on = 1;
    (void)ctl_entry(t, x, &y, w, &r);
    n = 2 + (t->brief != NULL) + (t->s->mine != 0); /* as wide as each other, from edge to edge */
    each = (w - CTL_GAP * (float)(n - 1)) / (float)n;
    b = nk_rect(x, y, each, ROW_H);
    if (t->brief != NULL) {
        if (ctl_button(t, b, T(gui_sweatbox_desk_sessions_briefing), "", SCT_PLAIN)) {
            t->brief_open = 1; /* it is where the panel is, so nothing else is */
            t->side = SIDE_AIRCRAFT;
            ctl_select(t, 0, 0);
            ctl_desk_go(t, DESK_SHUT);
        }
        b.x += each + CTL_GAP;
    }
    if (ctl_button(t, b, T(gui_sweatbox_desk_sessions_leave), "", SCT_PLAIN | LOOK_QUIET | off))
        ctl_say(t, 0, "leave");
    b.x += each + CTL_GAP;
    if (ctl_button(t, b, T(gui_sweatbox_desk_sessions_delete_all), "",
                   LOOK_DANGER | LOOK_ASK | LOOK_QUIET | (can ? can : t->v->nac + t->s->waiting > 0 ? 0 : LOOK_WHY(OFF_EMPTY))))
        ask(t, T(gui_sweatbox_desk_sessions_delete_title), T(gui_sweatbox_desk_sessions_delete_text), T(gui_sweatbox_desk_sessions_delete_yes),
            T(gui_sweatbox_desk_sessions_delete_no), delete_all);
    b.x += each + CTL_GAP;
    if (t->s->mine && ctl_button(t, b, T(gui_sweatbox_desk_sessions_close), "", LOOK_DANGER | LOOK_ASK | LOOK_QUIET | off))
        ask(t, T(gui_sweatbox_desk_sessions_close_title), T(gui_sweatbox_desk_sessions_close_text), T(gui_sweatbox_desk_sessions_close_yes),
            T(gui_sweatbox_desk_sessions_close_no), ctl_close_session);
    y += 50.0f;
    ctl_section(t, x, &y, w, T(gui_sweatbox_desk_sessions_others), 0, 0);
    others(t, x, &y, w);
    new_session(t, x, &y, w);
    return y - y0;
}

/* ---- settings ---- */

/* The settings are rows: at the left what it is and, below that, what it does; at the right margin what is set. */
#define SET_W 184.0f        /* a field with its button */

/* What it is, and what it does in as many lines as that needs. The row's height. */
static float told(ctl *t, float x, float y, float w, const char *name, const char *about, int off, int draw)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    if (draw)
        ctl_text(t, x, y + 5.0f, w, name, t->f->f->ui, off ? C_GREY : GW_TEXT);
    return 29.0f + gw_lines(cv, t->f->f->small, about, x, y + 23.0f, w, off ? C_GREY : GW_DIM, draw);
}

/* Something that is so or not: 1 when a click is to change it. */
static int tick(ctl *t, float x, float *y, float w, const char *name, const char *about, int on, int off)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    float h = told(t, x, *y, w - SET_W - 16.0f, name, about, off, 0);
    struct nk_rect r = nk_rect(x - 8.0f, *y, w + 16.0f, h), box = nk_rect(x + w - 18.0f, *y + (h - 18.0f) / 2.0f, 18.0f, 18.0f);
    const int hit = !off && flat(t, r, C_NONE, GW_HOVER);
    if (on)
        nk_fill_rect(cv, box, 4.0f, off ? C_GREY : GW_ACCENT);
    else
        nk_stroke_rect(cv, box, 4.0f, 1.5f, off ? C_GREY : GW_DIM);
    if (on) {
        nk_stroke_line(cv, box.x + 4.5f, box.y + 9.5f, box.x + 7.5f, box.y + 12.5f, 2.0f, GW_BG);
        nk_stroke_line(cv, box.x + 7.5f, box.y + 12.5f, box.x + 13.5f, box.y + 5.5f, 2.0f, GW_BG);
    }
    (void)told(t, x, *y, w - SET_W - 16.0f, name, about, off, 1);
    if (off)
        ctl_grey(t, r, off);
    *y += h + 4.0f;
    return hit;
}

/* The same for a command that is `word` and "on" or "off". */
static void check(ctl *t, float x, float *y, float w, const char *name, const char *about, const char *word, int on, int off)
{
    if (tick(t, x, y, w, name, about, on, off))
        say2(t, word, on ? " off" : " on");
}

/* A field with what is set, and a button that takes a part of its place once something else is in it. now: what the server has, NULL:
 * nothing to compare with (a name to add). `word` and the text are the command; an empty field sends `empty`. */
static void field(ctl *t, float x, float *y, float w, int id, char *text, int cap, char was[12], const char *now, const char *label,
                  const char *hint, const char *button, const char *word, const char *empty, const char *about, int off)
{
    const gui_fonts *f = t->f->f;
    float h = told(t, x, *y, w - SET_W - 16.0f, label, about, off, 1), bw = ctl_fit(t, button, 0, 62.0f);
    struct nk_rect r = nk_rect(x + w - SET_W, *y + (h - 30.0f) / 2.0f, SET_W, 30.0f);
    nk_flags fl = 0;
    int other;
    if (now != NULL && strcmp(was, now) != 0) {
        gw_copy(was, 12, now);
        gw_copy(text, (size_t)cap, now);
    }
    if (off) {
        nk_stroke_rect(nk_window_get_canvas(t->f->ctx), r, 4.0f, 1.0f, nk_rgb(32, 39, 49));
        ctl_text(t, r.x + 9.0f, r.y + 7.0f, r.w - 12.0f, text[0] ? text : hint, f->ui, C_GREY);
        ctl_grey(t, r, off);
    } else {
        other = (now == NULL ? text[0] != '\0' : strcmp(text, now) != 0) && (text[0] != '\0' || empty[0] != '\0');
        gw_at(t->f->ctx, nk_rect(r.x, r.y, r.w - (other ? bw + 6.0f : 0.0f), r.h));
        fl = sbw_edit(t->f, id, text, cap, nk_filter_ascii, hint, (nk_flags)NK_EDIT_FIELD | (nk_flags)NK_EDIT_SIG_ENTER);
        if (other && (ctl_button(t, nk_rect(r.x + r.w - bw, r.y, bw, r.h), button, "", SCT_FIRST) || (fl & NK_EDIT_COMMITED))) {
            say2(t, word, text[0] ? text : empty);
            if (now == NULL)
                text[0] = '\0';
        }
    }
    *y += h + 4.0f;
}

static void khz(gm_str *s, uint32_t v)
{
    gm_str_zpad(s, v / 1000u, 1);
    gm_str_putc(s, '.');
    gm_str_zpad(s, v % 1000u, 3);
}

static float page_settings(ctl *t, float x, float y, float w)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    const v2_sbx_server *g = &t->v->server;
    float y0 = y;
    int off = ctl_off(t), net = ctl_off_net(t);
    char z[800], n[SCT_RATING + 16];
    gm_str s;
    size_t i;
    ctl_heading(t, x, &y, w, T(gui_sweatbox_desk_nav_settings), NULL);
    if (t->s != NULL) {
        ctl_section(t, x, &y, w, T(gui_sweatbox_desk_settings_aircraft), 0, 0);
        check(t, x, &y, w, T(gui_sweatbox_desk_settings_spacing), T(gui_sweatbox_desk_settings_spacing_about), "spacing", t->s->spacing, off);
        check(t, x, &y, w, T(gui_sweatbox_desk_settings_autodel), T(gui_sweatbox_desk_settings_autodel_about), "autodel", t->s->delete_parked, off);
        check(t, x, &y, w, T(gui_sweatbox_desk_settings_reports), T(gui_sweatbox_desk_settings_reports_about), "reports", t->s->reports, off);
        y += 6.0f;
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_desk_settings_taxi_speed_about), SBX_TAXI_KT_MIN, SBX_TAXI_KT_MAX);
        n[0] = '\0';
        gm_str_init(&s, n, sizeof n);
        if (t->s->taxi_kt > 0)
            gm_str_u64(&s, t->s->taxi_kt);
        field(t, x, &y, w, EDIT_TAXI, t->taxi_kt, (int)sizeof t->taxi_kt, t->set[0], n, T(gui_sweatbox_desk_settings_taxi_speed),
              T(gui_sweatbox_desk_settings_taxi_speed_usual), T(gui_sweatbox_desk_settings_set), "taxispeed ", "normal", z, off);
        y += 14.0f;
        ctl_section(t, x, &y, w, T(gui_sweatbox_desk_settings_instructors), 0, 0);
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_desk_settings_operators), t->s->operators[0] ? t->s->operators : t->s->owner);
        ctl_text(t, x, y, w, z, f->ui, GW_TEXT);
        y += 28.0f;
        field(t, x, &y, w, EDIT_ALLOW, t->allow, (int)sizeof t->allow, NULL, NULL, T(gui_sweatbox_desk_settings_allow_name),
              T(gui_sweatbox_desk_settings_allow_hint), T(gui_sweatbox_desk_settings_allow), "allow ", "", T(gui_sweatbox_desk_settings_allow_about), off);
        gm_str_init(&s, n, sizeof n);
        khz(&s, t->s->freq_khz);
        field(t, x, &y, w, EDIT_FREQ, t->freq, (int)sizeof t->freq, t->set[1], n, T(gui_sweatbox_desk_settings_frequency), "136.975",
              T(gui_sweatbox_desk_settings_set), "freq ", "", T(gui_sweatbox_desk_settings_frequency_about), off);
        if (t->apt != NULL && t->apt->nfreq > 0) {
            char all[600];
            float room = w - gw_text_w(f->small, T(gui_sweatbox_desk_settings_frequencies)) - 130.0f;
            gm_str_init(&s, all, sizeof all);
            all[0] = '\0';
            for (i = 0; i < t->apt->nfreq && gw_text_w(f->small, all) < room; i++) { /* a large airport has many: one line of them */
                gm_str_puts(&s, i ? "    " : "");
                gm_str_puts(&s, t->apt->freq[i].name);
                gm_str_putc(&s, ' ');
                khz(&s, t->apt->freq[i].khz);
            }
            (void)text_snprintf(z, sizeof z, T(gui_sweatbox_desk_settings_frequencies), all);
            y += gw_lines(cv, f->small, z, x, y + 2.0f, w, GW_DIM, 1) + 4.0f;
        }
        y += 14.0f;
    }
    ctl_section(t, x, &y, w, T(gui_sweatbox_desk_settings_server), 0, 0);
    if (g->may_admin) {
        if (g->forced)
            y += gw_lines(cv, f->ui, T(gui_sweatbox_desk_settings_forced), x, y, w, GW_DIM, 1) + 10.0f;
        else
            check(t, x, &y, w, T(gui_sweatbox_desk_settings_sweatbox), T(gui_sweatbox_desk_settings_sweatbox_about), "sweatbox", g->enabled, net);
        sct_rating(g->min_rating, n);
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_desk_settings_rating_about), n);
        ctl_num(n, sizeof n, g->min_rating, 0);
        field(t, x, &y, w, EDIT_RATING, t->rating, (int)sizeof t->rating, t->set[2], n, T(gui_sweatbox_desk_settings_rating), "2",
              T(gui_sweatbox_desk_settings_set), "sweatbox rating ", "", z, net);
    }
    (void)text_snprintf(z, sizeof z, TN(gui_sweatbox_desk_settings_limits, g->max_sessions), (int)g->max_sessions, (int)g->max_aircraft);
    y += gw_lines(cv, f->small, z, x, y + 2.0f, w, GW_DIM, 1);
    return y + 10.0f - y0;
}

/* ---- all commands ---- */

/* In the order of a flight, then what is for the whole session. */
static const int GROUPS[] = {SBX_G_GROUND, SBX_G_TAKEOFF, SBX_G_PATTERN, SBX_G_AIR,     SBX_G_APPROACH, SBX_G_NAV,  SBX_G_XPDR,
                             SBX_G_PLAN,   SBX_G_ADD,     SBX_G_SIM,     SBX_G_SESSION, SBX_G_FILES,    SBX_G_DEBUG};

/* The group whose commands the aircraft selected can obey now; none in a session without any. */
static int group_now(const ctl *t)
{
    const v2_sbx_aircraft *a = ctl_sel(t);
    if (a == NULL)
        return t->s != NULL && t->v->nac == 0 ? -1 : SBX_G_GROUND;
    if (a->st == SBX_ST_HOLD_SHORT || a->st == SBX_ST_POSITION)
        return SBX_G_TAKEOFF;
    if (a->on_ground)
        return SBX_G_GROUND;
    return a->st >= SBX_ST_UPWIND && a->st <= SBX_ST_FINAL ? SBX_G_PATTERN : a->rules == 'I' && a->fms != 0 ? SBX_G_NAV : SBX_G_AIR;
}

/* Has it every word that was typed? 2: its name begins with the first one. */
static int fits(const sbx_cmd *c, const char *find)
{
    const char *what = sbx_cmd_what(c, text_lang_now);
    char word[32];
    size_t i, n;
    int best = 1, first = 1;
    for (;;) {
        find += strspn(find, " ");
        if (*find == '\0')
            return best;
        for (n = 0; find[n] != '\0' && find[n] != ' '; n++)
            if (n + 1u < sizeof word)
                word[n] = find[n];
        word[n < sizeof word ? n : sizeof word - 1u] = '\0';
        find += n;
        n = strlen(word);
        for (i = 0; i < n; i++)
            word[i] = word[i] >= 'A' && word[i] <= 'Z' ? (char)(word[i] - 'A' + 'a') : word[i];
        if (first && strncmp(c->name, word, n) == 0)
            best = 2;
        else if (strstr(c->name, word) == NULL && strstr(c->aliases, word) == NULL) {
            const char *p;
            size_t k;
            for (p = what; *p != '\0'; p++) { /* in any case */
                for (k = 0; k < n && (p[k] == word[k] || (p[k] >= 'A' && p[k] <= 'Z' && p[k] - 'A' + 'a' == word[k])); k++) {}
                if (k == n)
                    break;
            }
            if (*p == '\0')
                return 0;
        }
        first = 0;
    }
}

static void command(ctl *t, float x, float *y, float w, const sbx_cmd *c)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    float wide = w * 0.42f > 330.0f ? 330.0f : w * 0.42f, h, h2;
    char z[120], put[40];
    gm_str s;
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, c->name);
    gm_str_putc(&s, ' ');
    gm_str_puts(&s, c->params);
    h = gw_lines(cv, f->mono, z, 0, 0, wide - 2.0f * GW_EDGE, GW_TEXT, 0);
    h2 = gw_lines(cv, f->small, sbx_cmd_what(c, text_lang_now), 0, 0, w - wide - GW_EDGE, GW_DIM, 0);
    h = (h > h2 ? h : h2) + 8.0f;
    if (t->s != NULL && flat(t, nk_rect(x, *y, w, h), C_NONE, GW_HOVER)) {
        gm_str_init(&s, put, sizeof put);
        gm_str_puts(&s, c->name);
        gm_str_puts(&s, c->params[0] ? " " : "");
        ctl_write(t, put);
        ctl_desk_go(t, DESK_SHUT); /* the command line is with the map */
    }
    (void)gw_lines(cv, f->mono, z, x + GW_EDGE, *y + 4.0f, wide - 2.0f * GW_EDGE, GW_TEXT, 1);
    (void)gw_lines(cv, f->small, sbx_cmd_what(c, text_lang_now), x + wide, *y + 4.0f, w - wide - GW_EDGE, GW_DIM, 1);
    *y += h;
}

static float page_commands(ctl *t, float x, float y, float w)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    const char *find = t->cmd_find + strspn(t->cmd_find, " ");
    float y0 = y;
    size_t i, n = sbx_cmd_count();
    int g, pass, any = 0;
    char z[120];
    ctl_heading(t, x, &y, w, T(gui_sweatbox_desk_nav_commands), t->s != NULL ? T(gui_sweatbox_desk_commands_text) : NULL);
    (void)ctl_find(t, nk_rect(x, y, w, 30.0f), EDIT_FIND_CMD, t->cmd_find, (int)sizeof t->cmd_find, T(gui_sweatbox_desk_commands_find), 0);
    y += 44.0f;
    if (find[0] != '\0') {
        for (pass = 2; pass > 0; pass--)
            for (g = 0; g < (int)(sizeof GROUPS / sizeof GROUPS[0]); g++)
                for (i = 0; i < n; i++) {
                    const sbx_cmd *c = sbx_cmd_at(i);
                    if (c->group == GROUPS[g] && !(c->flags & SBX_C_HIDDEN) && fits(c, find) == pass) {
                        command(t, x, &y, w, c);
                        any = 1;
                    }
                }
        if (!any) {
            (void)text_snprintf(z, sizeof z, T(gui_sweatbox_desk_commands_none), t->cmd_find);
            ctl_text(t, x, y, w, z, f->ui, GW_DIM);
            y += 24.0f;
        }
        return y + 10.0f - y0;
    }
    for (g = 0; g < (int)(sizeof GROUPS / sizeof GROUPS[0]); g++) {
        unsigned bit = 1u << GROUPS[g];
        int open = (t->cmd_open & bit) != 0;
        float ax = x + GW_EDGE + 4.0f, ay = y + 15.0f;
        for (any = 0, i = 0; i < n; i++)
            any += sbx_cmd_at(i)->group == GROUPS[g] && !(sbx_cmd_at(i)->flags & SBX_C_HIDDEN);
        if (any == 0)
            continue;
        if (flat(t, nk_rect(x, y, w, 30.0f), GW_CARD, GW_HOVER))
            t->cmd_open ^= bit;
        nk_stroke_line(cv, open ? ax - 4.0f : ax - 2.0f, open ? ay - 2.0f : ay - 4.0f, open ? ax : ax + 2.0f, open ? ay + 2.0f : ay, 1.5f, GW_DIM);
        nk_stroke_line(cv, open ? ax : ax + 2.0f, open ? ay + 2.0f : ay, open ? ax + 4.0f : ax - 2.0f, open ? ay - 2.0f : ay + 4.0f, 1.5f, GW_DIM);
        ctl_text(t, x + 30.0f, y + 7.0f, w - 80.0f, sbx_group_name(GROUPS[g], text_lang_now), f->ui, GW_TEXT);
        ctl_num(z, sizeof z, any, 0);
        ctl_text_right(t, x + w - GW_EDGE, y + 8.0f, z, f->small, GW_DIM);
        y += 34.0f;
        for (i = 0; i < n && open; i++)
            if (sbx_cmd_at(i)->group == GROUPS[g] && !(sbx_cmd_at(i)->flags & SBX_C_HIDDEN))
                command(t, x, &y, w, sbx_cmd_at(i));
        y += open ? 8.0f : 0.0f;
    }
    return y + 10.0f - y0;
}

/* ---- all of it ---- */

/* What was refused, at the foot of the page: on the map it is over that. The height it takes. */
static float refusal(ctl *t, struct nk_rect r)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    float h;
    if (!t->toast_on)
        return 0.0f;
    h = gw_lines(cv, t->f->f->ui, t->toast.text, 0, 0, r.w - 80.0f, GW_TEXT, 0) + 22.0f;
    r = nk_rect(r.x + GW_EDGE, r.y + r.h - h - 10.0f, r.w - 2.0f * GW_EDGE, h);
    nk_fill_rect(cv, r, 6.0f, nk_rgb(72, 28, 33));
    nk_stroke_rect(cv, r, 6.0f, 1.0f, GW_ERR);
    (void)gw_lines(cv, t->f->f->ui, t->toast.text, r.x + 12.0f, r.y + 11.0f, r.w - 52.0f, GW_TEXT, 1);
    if (gw_shut(t->f->ctx, r.x + r.w - GW_EDGE, r.y + 6.0f, GW_TEXT))
        t->toast_on = 0;
    return h + 14.0f;
}

void ctl_desk(ctl *t, struct nk_rect r)
{
    static const struct {
        int desk;
        text_ref name;
    } NAV[] = {{DESK_SESSIONS, TR(gui_sweatbox_desk_nav_sessions)}, {DESK_SCENARIOS, TR(gui_sweatbox_desk_nav_scenarios)},
               {DESK_SAVED, TR(gui_sweatbox_desk_nav_saved)},       {DESK_NAVDATA, TR(gui_sweatbox_desk_nav_navdata)},
               {DESK_SETTINGS, TR(gui_sweatbox_desk_nav_settings)}, {DESK_COMMANDS, TR(gui_sweatbox_desk_nav_commands)}};
    const int alone = t->desk == DESK_SESSIONS && t->s == NULL; /* the first page has nothing beside it */
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    struct nk_rect body = r;
    struct nk_vec2 o;
    float w, x, nav = ctl_fit(t, T(gui_sweatbox_desk_nav_back), 0, NAV_W - 2.0f * GW_EDGE) + 2.0f * GW_EDGE;
    int i, page = t->desk;
    for (i = 0; i < (int)(sizeof NAV / sizeof NAV[0]); i++)
        nav = ctl_fit(t, text_get(text_lang_now, NAV[i].name), 0, nav - 2.0f * GW_EDGE) + 2.0f * GW_EDGE;
    nav = alone ? 0.0f : t->s != NULL ? NK_MAX(nav, t->col_list) : nav; /* the edge that the row above has */
    t->desk_nav = nav;
    body.x += nav;
    body.w -= nav;
    nk_fill_rect(cv, r, 0.0f, GW_BG);
    if (!alone) {
        nk_fill_rect(cv, nk_rect(r.x, r.y, nav, r.h), 0.0f, GW_PANEL);
        nk_stroke_line(cv, r.x + nav - 0.5f, r.y, r.x + nav - 0.5f, r.y + r.h, 1.0f, GW_LINE);
    }
    for (i = 0; i < (int)(sizeof NAV / sizeof NAV[0]) && !alone; i++) {
        struct nk_rect k = nk_rect(r.x + GW_EDGE, r.y + GW_EDGE + 34.0f * (float)i, nav - 2.0f * GW_EDGE, 30.0f);
        int on = page == NAV[i].desk;
        if (flat(t, k, on ? GW_ACCENT_DIM : C_NONE, on ? GW_ACCENT_DIM : GW_HOVER) && !on)
            ctl_desk_go(t, NAV[i].desk);
        ctl_text(t, k.x + 10.0f, k.y + 7.0f, k.w - 20.0f, text_get(text_lang_now, NAV[i].name), t->f->f->ui, on ? GW_TEXT : GW_DIM);
    }
    if (t->s != NULL && ctl_button(t, nk_rect(r.x + GW_EDGE, r.y + r.h - 30.0f - GW_EDGE, nav - 2.0f * GW_EDGE, 30.0f), T(gui_sweatbox_desk_nav_back), "", SCT_PLAIN))
        ctl_desk_go(t, DESK_SHUT);
    if (t->desk != t->desk_was && t->desk == DESK_COMMANDS) { /* it was opened */
        t->cmd_open = group_now(t) >= 0 ? 1u << group_now(t) : 0;
        t->cmd_find[0] = '\0';
        sbw_focus(t->w, EDIT_FIND_CMD, 0);
    }
    if (alone && (t->desk != t->desk_was || !t->start_shown))
        ctl_start_shown(t);
    t->start_shown = alone;
    t->desk_was = t->desk;
    body.h -= refusal(t, body);
    if (t->desk == DESK_SHUT || !ctl_scroll_begin(t, "sbx-desk", body, &t->desk_x, &t->desk_y, t->desk_tall, GW_BG, &o, &w))
        return;
    w = body.w - 2.0f * PAGE_SIDE > PAGE_W ? PAGE_W : body.w - 2.0f * PAGE_SIDE;
    x = (float)(int)(o.x + (body.w - w) / 2.0f);
    o.y += alone ? fmaxf(18.0f, (float)(int)((body.h - 420.0f) * 0.3f)) : 18.0f;
    switch (t->desk) {
    case DESK_SESSIONS: t->desk_tall = page_sessions(t, x, o.y, w); break;
    case DESK_SETTINGS: t->desk_tall = page_settings(t, x, o.y, w); break;
    case DESK_COMMANDS: t->desk_tall = page_commands(t, x, o.y, w); break;
    case DESK_NAVDATA: t->desk_tall = ctl_nav_page(t, x, o.y, w); break;
    default: t->desk_tall = page_files(t, x, o.y, w, t->desk - DESK_SCENARIOS); break;
    }
    t->desk_tall += 36.0f;
    ctl_scroll_end(t);
}

/* ---- the scenario's briefing -------------------------------------------------------------------- */

#define BRIEF_TOP 60.0f     /* its two titles */

void ctl_brief_frame(ctl *t)
{
    int paused = t->s != NULL && t->s->paused;
    if (t->s != NULL && t->brief_paused && !paused) /* it was read, and "Continue" pressed */
        t->brief_open = 0;
    t->brief_paused = paused;
}

struct nk_rect ctl_briefing_at(const ctl *t, struct nk_rect map)
{
    float w = t->f->area.w < 1100.0f ? 270.0f : 300.0f, h;
    if (t->brief == NULL || !t->brief_open || t->sel != 0 || t->side == SIDE_ADD || t->desk != DESK_SHUT)
        return nk_rect(map.x, map.y, 0, 0);
    w = w > map.w - 20.0f ? map.w - 20.0f : w;
    h = gw_lines(nk_window_get_canvas(t->f->ctx), t->f->f->ui, t->brief, 0, 0, w - 2.0f * GW_EDGE, GW_TEXT, 0) + BRIEF_TOP + 20.0f;
    return nk_rect(map.x + map.w - w, map.y, w, h > map.h ? map.h : h);
}

void ctl_briefing(ctl *t, struct nk_rect r)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    const gui_fonts *f = t->f->f;
    struct nk_vec2 o;
    float w, tall;
    if (r.w <= 0.0f)
        return;
    nk_fill_rect(cv, r, 0.0f, GW_PANEL);
    nk_stroke_rect(cv, nk_rect(r.x - 0.5f, r.y - 1.0f, r.w + 2.0f, r.h + 0.5f), 0.0f, 1.0f, GW_LINE);
    ctl_text(t, r.x + GW_EDGE, r.y + 10.0f, r.w - 60.0f, T(gui_sweatbox_desk_sessions_briefing), f->title, GW_TEXT);
    ctl_text(t, r.x + GW_EDGE, r.y + 36.0f, r.w - 2.0f * GW_EDGE, t->brief_title, f->ui, GW_DIM);
    if (gw_shut(ctx, r.x + r.w - GW_EDGE, r.y + 9.0f, GW_DIM))
        t->brief_open = 0;
    tall = gw_lines(cv, f->ui, t->brief, 0, 0, r.w - 2.0f * GW_EDGE, GW_TEXT, 0);
    r = nk_rect(r.x + 2.0f, r.y + BRIEF_TOP, r.w - 2.0f, r.h - BRIEF_TOP - 8.0f);
    if (!ctl_scroll_begin(t, "sbx-brief", r, &t->brief_x, &t->brief_y, tall, GW_PANEL, &o, &w))
        return;
    (void)gw_lines(nk_window_get_canvas(ctx), f->ui, t->brief, o.x + GW_EDGE - 2.0f, o.y, r.w + 2.0f - 2.0f * GW_EDGE, GW_TEXT, 1);
    ctl_scroll_end(t);
}

/* ---- nothing to steer ----------------------------------------------------------------------------- */

/* A card in the middle: what is the matter, and what can be done. busy: something is being done about it, so that goes round in place of a
 * dot. Returns 1 when its button was pressed. */
static int card(ctl *t, struct nk_rect a, struct nk_color dot, int busy, const char *title, const char *text, const char *button)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const gui_fonts *f = t->f->f;
    float w = a.w - 40.0f > 470.0f ? 470.0f : a.w - 40.0f, th = gw_lines(cv, f->ui, text, 0, 0, w - 56.0f, GW_DIM, 0),
          h = 72.0f + th + (button != NULL ? 52.0f : 8.0f);
    struct nk_rect r = nk_rect((float)(int)(a.x + (a.w - w) / 2.0f), (float)(int)(a.y + (a.h - h) * 0.42f), w, h);
    nk_fill_rect(cv, r, 10.0f, GW_CARD);
    nk_stroke_rect(cv, r, 10.0f, 1.0f, GW_LINE);
    if (busy)
        ctl_spinner(t, r.x + 34.0f, r.y + 34.0f, 6.5f, dot);
    else
        gw_dot(cv, r.x + 33.0f, r.y + 34.0f, 4.5f, dot);
    ctl_text(t, r.x + 48.0f, r.y + 24.0f, w - 76.0f, title, f->title, GW_TEXT);
    (void)gw_lines(cv, f->ui, text, r.x + 28.0f, r.y + 60.0f, w - 56.0f, GW_DIM, 1);
    return button != NULL && ctl_button(t, nk_rect(r.x + 28.0f, r.y + h - 54.0f, w - 56.0f, 32.0f), button, "", SCT_FIRST);
}

int ctl_nothing(ctl *t, struct nk_rect r)
{
    const char *why;
    char z[800], rating[SCT_RATING];
    int net = sbw_net(t->w, &why), state = t->v->state;
    const char *name = sbw_net_name(t->w);
    switch (net) {
    case SBW_NO_NET:
        if (card(t, r, GW_FAINT, 0, T(gui_sweatbox_nothing_no_network), T(gui_sweatbox_nothing_no_network_text), T(gui_sweatbox_nothing_edit)))
            sbw_go(t->w, SBW_SCENARIO);
        return 1;
    case SBW_CONNECTING:
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_nothing_connecting_named), name);
        (void)card(t, r, GW_WARN, 1, T(gui_sweatbox_nothing_connecting), name[0] ? z : T(gui_sweatbox_nothing_connecting_text), NULL);
        return 1;
    case SBW_FAILED:
        if (card(t, r, GW_ERR, 0, T(gui_sweatbox_nothing_failed), why[0] ? why : T(gui_sweatbox_nothing_no_answer), T(gui_sweatbox_nothing_retry)))
            sbw_retry(t->w);
        return 1;
    default: break;
    }
    if (net == SBW_LOST || state == SBXC_UNKNOWN) {
        if (t->s != NULL)
            return 0; /* what was is still shown, under a card */
        if (card(t, r, GW_WARN, 1, net == SBW_LOST ? T(gui_sweatbox_nothing_lost) : T(gui_sweatbox_nothing_asking),
                 net == SBW_LOST ? T(gui_sweatbox_nothing_lost_text) : T(gui_sweatbox_nothing_asking_text),
                 net == SBW_LOST ? T(gui_sweatbox_nothing_retry) : NULL))
            sbw_retry(t->w);
        return 1;
    }
    if (state == SBXC_UNSUPPORTED) {
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_nothing_unsupported_named), name);
        if (card(t, r, GW_FAINT, 0, T(gui_sweatbox_nothing_unsupported), name[0] ? z : T(gui_sweatbox_nothing_unsupported_text), T(gui_sweatbox_nothing_edit)))
            sbw_go(t->w, SBW_SCENARIO);
        return 1;
    }
    if (state == SBXC_OFF) {
        const v2_sbx_server *g = &t->v->server;
        if (card(t, r, GW_FAINT, 0, T(gui_sweatbox_nothing_off),
                 g->forced ? T(gui_sweatbox_nothing_off_forced) : g->may_admin ? T(gui_sweatbox_nothing_off_admin) : T(gui_sweatbox_nothing_off_text),
                 g->may_admin && !g->forced ? T(gui_sweatbox_nothing_switch_on) : NULL))
            (void)sbw_send(t->w, 0, "sweatbox on");
        return 1;
    }
    if (state == SBXC_FORBIDDEN) {
        sct_rating(t->v->server.min_rating, rating);
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_nothing_forbidden_text), rating);
        (void)card(t, r, GW_WARN, 0, T(gui_sweatbox_nothing_forbidden), z, NULL);
        return 1;
    }
    return 0;
}

/* Over the session while there is no connection: it is seen, and cannot be touched. */
void ctl_lost(ctl *t, struct nk_rect r)
{
    nk_fill_rect(nk_window_get_canvas(t->f->ctx), r, 0.0f, nk_rgba(14, 18, 24, 170));
    if (sbw_net(t->w, NULL) != SBW_LOST)
        (void)card(t, r, GW_WARN, 1, T(gui_sweatbox_nothing_asking), T(gui_sweatbox_nothing_asking_text), NULL);
    else if (card(t, r, GW_WARN, 1, T(gui_sweatbox_nothing_lost), T(gui_sweatbox_nothing_lost_session), T(gui_sweatbox_nothing_retry)))
        sbw_retry(t->w);
}

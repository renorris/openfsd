/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The lower part of the Scenario tab (ui_sbxair.h): the aircraft as a table
 * that is edited like a spreadsheet, and when they join as a time line.
 *
 * The table: a row is an aircraft or a heading, the last one is empty and
 * becomes an aircraft with what is typed in it. The cursor is a cell; rows are
 * chosen by their number, with Shift, or by dragging over them. A cell is
 * edited in its place by a field (edkit.h, EDK_CELL) that is about the row's
 * id and the column. What is wrong is marked at the cell where it is. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gui/ui_sbxair.h"
#include "text/gui.h"

#define ROW 24.0f
#define HEAD 25.0f
#define STRIP 36.0f
#define BAR 11.0f
#define NUM 40.0f
#define LEAST_W 40.0f
#define TWICE_S 0.4

static const float WIDE[AED_COLS] = {84, 58, 156, 50, 50, 50, 60, 130, 62, 52, 130, 90, 84, 80, 120};
#define SELDOM (1u << AED_C_XPDR | 1u << AED_C_ENGINE | 1u << AED_C_NOTE) /* not shown at first: they are in the panel */

typedef struct {
    struct nk_rect all, rows; /* the table without its bars; the rows of it */
    float fixed;              /* where the columns that can be scrolled begin */
    float across, high;       /* of everything */
} grid;

static float whole(float v) { return floorf(v + 0.5f); }
static float minf(float a, float b) { return a < b ? a : b; }
static float maxf(float a, float b) { return a > b ? a : b; }

static struct nk_color faded(struct nk_color c, int a)
{
    c.a = (nk_byte)a;
    return c;
}

/* ---- the columns -------------------------------------------------------------------------- */

void air_columns_load(airtab *t)
{
    const char *z = sbw_conf(t->w, "air.columns"), *off = sbw_conf(t->w, "air.hidden");
    int i, bits;
    t->hidden = off[0] && slice_to_int(slice_cstr(off), 0, (1 << AED_COLS) - 1, &bits) == 0 ? (unsigned)bits & ~1u : SELDOM;
    memcpy(t->wide, WIDE, sizeof t->wide);
    for (i = 0; i < AED_COLS && *z; i++) {
        size_t n = strcspn(z, " ");
        int v;
        if (slice_to_int(slice_make(z, n), (int)LEAST_W, 900, &v) == 0)
            t->wide[i] = (float)v;
        z += n;
        z += *z == ' ';
    }
}

static int hidden(const airtab *t, int col) { return (t->hidden >> (unsigned)col & 1u) != 0; }

static void columns_save(airtab *t)
{
    char z[120];
    gm_str s;
    int i;
    gm_str_init(&s, z, sizeof z);
    for (i = 0; i < AED_COLS; i++) {
        if (i > 0)
            gm_str_putc(&s, ' ');
        gm_str_u64(&s, (uint64_t)t->wide[i]);
    }
    sbw_conf_set(t->w, "air.columns", z);
}

void air_column(airtab *t, int col, int on)
{
    char z[24];
    gm_str s;
    if (col <= 0 || col >= AED_COLS)
        return;
    t->hidden = on ? t->hidden & ~(1u << (unsigned)col) : t->hidden | 1u << (unsigned)col;
    gm_str_init(&s, z, sizeof z);
    gm_str_u64(&s, t->hidden);
    sbw_conf_set(t->w, "air.hidden", z);
    while (t->e.col > 0 && hidden(t, t->e.col))
        t->e.col--;
    t->reveal = 1;
}

/* What each one gets of the room there is. */
static void columns(airtab *t, float room)
{
    int c, last = 0;
    float all = 0.0f;
    for (c = 0; c < AED_COLS; c++) {
        t->now[c] = hidden(t, c) ? 0.0f : t->wide[c];
        all += t->now[c];
        last = hidden(t, c) ? last : c;
    }
    if (all < room)
        t->now[last] += room - all;
}

static struct nk_rect cell_rect(const airtab *t, const grid *g, size_t row, int col)
{
    float x = g->all.x + NUM, y = g->rows.y + ROW * (float)row - t->ty;
    int c;
    if (col > 0) {
        x += t->now[0] - t->tx;
        for (c = 1; c < col; c++)
            x += t->now[c];
    }
    return nk_rect(whole(x), whole(y), t->now[col], ROW);
}

static int col_at(const airtab *t, const grid *g, float x)
{
    float at = g->all.x + NUM;
    int c;
    if (x < at)
        return -1;
    if (x < at + t->now[0])
        return 0;
    at += t->now[0] - t->tx;
    for (c = 1; c < AED_COLS; c++) {
        at += t->now[c];
        if (x < at)
            return c;
    }
    return AED_COLS;
}

static long row_at(const airtab *t, const grid *g, float y) { return (long)floorf((y - g->rows.y + t->ty) / ROW); }
static size_t rows_of(const airtab *t) { return t->e.nview + 1u; }

/* ---- the cell being edited ------------------------------------------------------------------ */

/* What the field in the table is about: the row's id (0: the empty one) and the column. */
static unsigned long about_cell(unsigned id, int col) { return (unsigned long)id * 32ul + (unsigned long)col + 1ul; }

int air_cell_apply(airtab *t, unsigned long about, const char *text, int commit, char *why, size_t cap)
{
    aed *e = &t->e;
    unsigned id = (unsigned)((about - 1ul) / 32ul);
    aed_col c = (aed_col)((about - 1ul) % 32ul);
    size_t row;
    if (id == 0) {
        while (*text == ' ')
            text++;
        if (*text == '\0')
            return 0;
        if (aed_add(e, c, text, commit, why, cap) != 0)
            return -1;
        if (commit)
            t->at_new = 0;
        return 0;
    }
    row = aed_find_id(e, id);
    if (!commit)
        return aed_test(e, row, c, text, why, cap);
    if (e->nmark > 1 && aed_marked(e, row) && t->k.f.chord == 0 && t->k.ctx->input.keyboard.keys[NK_KEY_CTRL].down) {
        int n = aed_set_marked(e, c, text, why, cap); /* Ctrl+Enter */
        return n < 0 ? -1 : 0;
    }
    return aed_set(e, row, c, text, why, cap);
}

/* The field opens on the cell the cursor is in; start: what was typed on it. */
static void edit(airtab *t, const char *start)
{
    aed *e = &t->e;
    char z[AED_CELL];
    const sbx_air_entry *x = t->at_new ? NULL : aed_row(e, e->cur);
    if (x == NULL) {
        t->at_new = 1;
        edk_edit(&t->k, AF_CELL, about_cell(0, e->col), "", start);
    } else if (!x->is_ac) {
        if (strchr(x->text, '\n') != NULL) { /* more than fits into a row */
            t->panel = AIR_ONE;
            if (start == NULL)
                edk_focus(&t->k, AF_HEADING_TEXT);
            else /* typed over, as any other cell */
                edk_edit(&t->k, AF_HEADING_TEXT, (unsigned long)air_id(t, e->cur) * 2ul, x->text, start);
            return;
        }
        edk_edit(&t->k, AF_CELL, about_cell(air_id(t, e->cur), 0), x->text, start);
    } else if (!aed_fits(e, e->cur, (aed_col)e->col)) {
        t->panel = AIR_ONE;
        t->reveal = 1;
        air_refuse(t, t->cursor, T(gui_scenario_no_long_list));
        return;
    } else {
        aed_get(e, e->cur, (aed_col)e->col, z, sizeof z);
        edk_edit(&t->k, AF_CELL, about_cell(air_id(t, e->cur), e->col), z, start);
    }
    t->k.sg_on = 1; /* what it could be is shown at once */
    t->reveal = 1;
}

/* The cursor by rows and columns; below the last row is the empty one. */
static void step(airtab *t, long rows, int cols, int extend)
{
    aed *e = &t->e;
    int c = e->col + cols, by = cols < 0 ? -1 : 1;
    t->reveal = 2;
    while (cols != 0 && c > 0 && c < AED_COLS && hidden(t, c))
        c += by;
    while (c >= AED_COLS || (c > 0 && hidden(t, c))) /* none on that side: the last there is */
        c--;
    c = c < 0 ? 0 : c;
    cols = c - e->col;
    if (e->nview == 0 || t->at_new) {
        e->col = c;
        if (rows < 0 && e->nview > 0) {
            t->at_new = 0;
            aed_go(e, e->nview - 1u, -1, 0);
        } else
            t->at_new = 1;
        return;
    }
    if (rows > 0 && e->cur + 1u >= e->nview && !extend) {
        t->at_new = 1;
        aed_mark_none(e);
        return;
    }
    aed_step_by(e, rows, cols, extend);
}

void air_table_left(airtab *t)
{
    aed *e = &t->e;
    int id, how = edk_left(&t->k, &id);
    if (id == AF_FIND && how == EDK_ENTER) {
        if (!aed_search(e, t->find, air_shift(t)) && t->find[0])
            sbw_say(t->w, SBW_NOTE, T(gui_scenario_say_not_found));
        t->at_new = 0;
        t->reveal = 2;
        edk_focus(&t->k, AF_FIND);
        return;
    }
    if (id != AF_CELL)
        return;
    switch (how) {
    case EDK_ENTER:
        if (t->back_col >= 0)
            e->col = t->back_col;
        t->back_col = -1;
        step(t, 1, 0, 0);
        break;
    case EDK_TAB:
    case EDK_BACKTAB:
        if (t->back_col < 0)
            t->back_col = e->col;
        step(t, 0, how == EDK_TAB ? 1 : -1, 0);
        break;
    case EDK_UP: step(t, -1, 0, 0); break;
    case EDK_DOWN: step(t, 1, 0, 0); break;
    default: break;
    }
}

/* ---- keys ------------------------------------------------------------------------------------ */

static void shift_times(airtab *t, int by)
{
    const sbx_acdef *d = t->at_new ? NULL : aed_current(&t->e);
    if (d == NULL)
        return;
    (void)aed_shift_time(&t->e, t->e.cur, d->delay_s + by);
    aed_seal(&t->e);
}

void air_keys(airtab *t)
{
    edk *k = &t->k;
    aed *e = &t->e;
    struct nk_input *in = &k->ctx->input;
    int shift = air_shift(t), page = (int)(t->cells.h / ROW) - 1;
    struct nk_rect at = t->low == AIR_TABLE ? t->cursor : nk_rect(t->cells.x + 60.0f, t->cells.y, 1.0f, 1.0f);
    int cols = 0;
    long rows = 0;
    page = page < 1 ? 1 : page;
    if (k->f.chord == GK_F1 + 1 || k->f.chord == GK_INSERT) {
        if (k->f.chord == GK_INSERT)
            air_do(t, AM_NEW, at);
        else {
            t->low = AIR_TABLE;
            edit(t, NULL);
        }
        k->f.chord = 0;
        return;
    }
    if (k->f.mods & GK_MOD_CMD) {
        int c = k->f.chord;
        k->f.chord = 0;
        if (c == 'D')
            air_do(t, e->nmark > 1 ? AM_FILL : AM_DUPLICATE, at);
        else if (c == 'F')
            edk_focus(k, AF_FIND);
        else
            k->f.chord = c;
    }
    if (k->f.chord == GK_ESC) {
        (void)aed_cancel(e);
        k->hold = 0;
        t->going = 0;
        t->chip = 0;
        k->f.chord = 0;
    }
    rows += edk_key(k, NK_KEY_DOWN);
    rows -= edk_key(k, NK_KEY_UP);
    rows += edk_key(k, NK_KEY_SCROLL_DOWN) ? page : 0;
    rows -= edk_key(k, NK_KEY_SCROLL_UP) ? page : 0;
    cols += edk_key(k, NK_KEY_RIGHT);
    cols -= edk_key(k, NK_KEY_LEFT);
    if (t->low == AIR_TIMES && cols != 0) {
        shift_times(t, cols * (shift ? 300 : 30));
        cols = 0;
    }
    if (edk_key(k, NK_KEY_TAB)) {
        if (t->back_col < 0)
            t->back_col = e->col;
        step(t, 0, shift ? -1 : 1, 0);
    } else if (rows != 0 || cols != 0) {
        t->back_col = -1;
        step(t, rows, cols, shift && rows != 0);
    }
    if (edk_key(k, NK_KEY_TEXT_LINE_START))
        step(t, 0, -AED_COLS, 0);
    if (edk_key(k, NK_KEY_TEXT_LINE_END))
        step(t, 0, AED_COLS, 0);
    (void)edk_key(k, NK_KEY_SCROLL_START);
    (void)edk_key(k, NK_KEY_SCROLL_END);
    if (edk_key(k, NK_KEY_TEXT_SELECT_ALL))
        air_do(t, AM_ALL, at);
    if (edk_key(k, NK_KEY_COPY))
        air_do(t, AM_COPY, at);
    if (edk_key(k, NK_KEY_CUT))
        air_do(t, AM_CUT, at);
    if (edk_key(k, NK_KEY_PASTE))
        air_do(t, AM_PASTE, at);
    if (edk_key(k, NK_KEY_DEL) || edk_key(k, NK_KEY_BACKSPACE))
        air_do(t, e->nmark > 0 || e->col == AED_C_CALLSIGN || t->low == AIR_TIMES ? AM_DELETE : AM_CLEAR, at);
    if (t->low == AIR_TABLE) {
        if (edk_key(k, NK_KEY_ENTER))
            edit(t, NULL);
        else if (in->keyboard.text_len > 0 && in->keyboard.text[0] != ' ') {
            char z[NK_INPUT_MAX + 1];
            size_t n = (size_t)in->keyboard.text_len < sizeof z ? (size_t)in->keyboard.text_len : sizeof z - 1u;
            memcpy(z, in->keyboard.text, n);
            z[n] = '\0';
            in->keyboard.text_len = 0;
            edit(t, z);
        }
    }
    in->keyboard.text_len = 0;
}

/* ---- the mouse on the table --------------------------------------------------------------------- */

static int button(const airtab *t, enum nk_buttons b, struct nk_rect r)
{
    return edk_over(&t->k, r) && nk_input_is_mouse_pressed(&t->k.ctx->input, b);
}

static void head_menu(airtab *t, struct nk_rect at, int col)
{
    edk_item it[6 + AED_COLS];
    static char label[AED_COLS][160];
    size_t n = 4;
    int c;
    const aed *e = &t->e;
    memset(it, 0, sizeof it);
    t->menu_col = col;
    it[0].text = T(gui_scenario_table_sort_up), it[0].id = AM_SORT_UP;
    it[1].text = T(gui_scenario_table_sort_down), it[1].id = AM_SORT_DOWN;
    it[2].text = T(gui_scenario_table_sort_file), it[2].id = AM_SORT_FILE, it[2].flags = EDK_LINE | (e->sort < 0 ? EDK_OFF : 0);
    it[3].text = T(gui_scenario_table_sort_keep), it[3].id = AM_SORT_KEEP, it[3].flags = e->sort < 0 ? EDK_OFF : 0;
    it[n].text = T(gui_scenario_table_hide), it[n].id = AM_HIDE, it[n++].flags = EDK_LINE | (col == 0 ? EDK_OFF : 0);
    for (c = 1; c < AED_COLS; c++)
        if (hidden(t, c)) {
            (void)text_snprintf(label[c], sizeof label[c], T(gui_scenario_table_show), aed_col_name((aed_col)c));
            it[n].text = label[c], it[n++].id = AM_SHOW + c;
        }
    edk_menu(&t->k, AO_HEAD, at, it, n, 0.0f);
}

/* How wide a column would have to be for all it has. */
static float fitting(const airtab *t, int col)
{
    float w = gw_text_w(t->k.f.f->small, aed_col_name((aed_col)col)) + 26.0f;
    char z[AED_CELL];
    size_t i;
    for (i = 0; i < t->e.nview && i < 500u; i++)
        if (aed_aircraft(&t->e, i) != NULL) {
            aed_get(&t->e, i, (aed_col)col, z, sizeof z);
            w = maxf(w, gw_text_w(t->k.f.f->ui, z) + 18.0f);
        }
    return whole(maxf(LEAST_W, minf(w, 420.0f)));
}

static void head_mouse(airtab *t, const grid *g)
{
    edk *k = &t->k;
    const struct nk_mouse *m = &k->ctx->input.mouse;
    struct nk_rect r = nk_rect(g->all.x, g->all.y, g->all.w, HEAD);
    int c, edge = -1, col;
    if (k->hold == AO_COL) {
        t->wide[t->size_col] = whole(maxf(LEAST_W, minf(k->hold_was + m->pos.x - k->hold_from, 900.0f)));
        if (!m->buttons[NK_BUTTON_LEFT].down)
            columns_save(t);
        return;
    }
    if (!edk_over(k, r) || k->hold)
        return;
    for (c = 0; c < AED_COLS; c++) {
        struct nk_rect q = cell_rect(t, g, 0, c);
        if (hidden(t, c))
            continue;
        if (fabsf(m->pos.x - (q.x + q.w)) <= 4.0f && (c == 0 || q.x + q.w > g->fixed))
            edge = c;
    }
    col = col_at(t, g, m->pos.x);
    if (button(t, NK_BUTTON_LEFT, r)) {
        if (edge >= 0) {
            if (t->press_id == 0xffffffffu && t->press_col == edge && k->f.now - t->press_at < TWICE_S) {
                t->wide[edge] = fitting(t, edge);
                columns_save(t);
                t->press_id = 0;
                return;
            }
            t->press_id = 0xffffffffu;
            t->press_col = edge;
            t->press_at = k->f.now;
            k->hold = AO_COL;
            k->hold_from = m->pos.x;
            k->hold_was = t->now[edge];
            t->size_col = edge;
        } else if (col >= 0 && col < AED_COLS) {
            t->menu_col = col;
            air_do(t, t->e.sort != col ? AM_SORT_UP : !t->e.sort_down ? AM_SORT_DOWN : AM_SORT_FILE, r);
        } else if (col < 0)
            air_do(t, AM_SORT_FILE, r);
    } else if (button(t, NK_BUTTON_RIGHT, r) && col >= 0 && col < AED_COLS)
        head_menu(t, nk_rect(m->pos.x, m->pos.y, 1.0f, 1.0f), col);
    if (edge >= 0)
        edk_tip(k, r, T(gui_scenario_table_width_hint));
    else if (col >= 0 && col < AED_COLS)
        edk_tip(k, r, T(gui_scenario_table_head_hint));
}

static void context(airtab *t, struct nk_rect at)
{
    aed *e = &t->e;
    edk_item it[24];
    size_t n = 0, i;
    static char label[4][AED_LABEL];
    int ac = air_chosen(t) > 0, any = !t->at_new && (e->cur < e->nview), empty = e->col > (int)AED_C_RULES && e->col != (int)AED_C_ENGINE;
    memset(it, 0, sizeof it);
    t->menu_issues = 0;
#define ITEM(z, nt, w, fl) (it[n].text = (z), it[n].note = (nt), it[n].id = (w), it[n].flags = (fl), n++)
    for (i = 0; any && i < e->issues.n && t->menu_issues < 4; i++)
        if (e->issues.v[i].surface == (int)e->view[e->cur] &&
            aed_fix_label(e, &e->issues.v[i], label[t->menu_issues], sizeof label[0]) == 1) {
            t->menu_issue[t->menu_issues] = e->issues.v[i];
            ITEM(label[t->menu_issues], T(gui_scenario_table_fixes), AM_FIX + t->menu_issues, 0);
            t->menu_issues++;
        }
    ITEM(T(gui_scenario_table_change), T(gui_scenario_key_enter), AM_EDIT, n ? EDK_LINE : 0);
    ITEM(T(gui_scenario_table_fill_down), e->nmark > 1 ? T(gui_scenario_key_fill) : T(gui_scenario_table_fill_choose), AM_FILL, e->nmark > 1 ? 0 : EDK_OFF);
    ITEM(e->nmark > 1 ? T(gui_scenario_table_empty_many) : T(gui_scenario_table_empty), empty ? e->nmark > 1 ? "" : T(gui_scenario_key_delete) : T(gui_scenario_table_empty_not), AM_CLEAR,
         any && empty ? 0 : EDK_OFF);
    ITEM(T(gui_scenario_table_copy), T(gui_scenario_key_copy), AM_COPY, EDK_LINE | (any ? 0 : EDK_OFF));
    ITEM(T(gui_scenario_table_cut), T(gui_scenario_key_cut), AM_CUT, any ? 0 : EDK_OFF);
    ITEM(T(gui_scenario_table_paste), T(gui_scenario_key_paste), AM_PASTE, 0);
    ITEM(T(gui_scenario_table_new_below), T(gui_scenario_key_insert), AM_NEW, EDK_LINE);
    ITEM(T(gui_scenario_table_heading_below), "", AM_HEADING, 0);
    ITEM(T(gui_scenario_table_duplicate_row), e->nmark > 1 ? "" : T(gui_scenario_key_duplicate), AM_DUPLICATE, any ? 0 : EDK_OFF);
    ITEM(T(gui_scenario_table_move_up), e->sort < 0 ? "" : T(gui_scenario_table_sorted), AM_UP, any && e->sort < 0 ? EDK_LINE : EDK_LINE | EDK_OFF);
    ITEM(T(gui_scenario_table_move_down), e->sort < 0 ? "" : T(gui_scenario_table_sorted), AM_DOWN, any && e->sort < 0 ? 0 : EDK_OFF);
    ITEM(T(gui_scenario_table_see), "", AM_CENTRE, ac ? 0 : EDK_OFF);
    ITEM(T(gui_scenario_table_delete_row), T(gui_scenario_key_delete), AM_DELETE, EDK_LINE | (any ? EDK_RISK : EDK_OFF));
#undef ITEM
    edk_menu(&t->k, AO_CONTEXT, at, it, n, 0.0f);
}

static void rows_mouse(airtab *t, const grid *g)
{
    edk *k = &t->k;
    aed *e = &t->e;
    struct nk_mouse *m = &k->ctx->input.mouse;
    int down = m->buttons[NK_BUTTON_LEFT].down != 0, shift = air_shift(t), ctrl = k->ctx->input.keyboard.keys[NK_KEY_CTRL].down != 0, col;
    long row = row_at(t, g, m->pos.y);
    if (edk_over(k, g->all) && k->hold == 0 && m->scroll_delta.y != 0.0f) {
        if (shift)
            t->tx -= m->scroll_delta.y * 60.0f;
        else
            t->ty -= m->scroll_delta.y * ROW * 2.0f;
        m->scroll_delta.y = 0.0f;
    }
    if (edk_over(k, g->all) && k->hold == 0 && m->scroll_delta.x != 0.0f) {
        t->tx -= m->scroll_delta.x * 60.0f;
        m->scroll_delta.x = 0.0f;
    }
    if (k->hold == AO_CELLS || k->hold == AO_ROWS) { /* held: the table follows at its edges */
        float by = m->pos.y < g->rows.y ? -ROW / 3.0f : m->pos.y > g->rows.y + g->rows.h ? ROW / 3.0f : 0.0f;
        if (by != 0.0f && down) {
            t->ty += by;
            k->again = 1;
        }
    }
    if (k->hold == AO_CELLS && down && e->nview > 0) {
        size_t r = row < 0 ? 0u : (size_t)row >= e->nview ? e->nview - 1u : (size_t)row;
        if (fabsf(m->pos.y - t->grab_y) > 4.0f && r != e->cur && !t->at_new)
            aed_go(e, r, -1, 1);
        return;
    }
    if (k->hold == AO_ROWS) {
        size_t from = aed_find_id(e, t->grab);
        float y = (m->pos.y - g->rows.y + t->ty) / ROW + 0.5f;
        if (fabsf(m->pos.y - t->grab_y) > 5.0f)
            t->going = 1;
        t->drop = y < 0.0f ? 0u : (size_t)y > e->nview ? e->nview : (size_t)y;
        if (!down && t->going) {
            t->going = 0;
            if (e->sort >= 0)
                air_refuse(t, nk_rect(g->all.x, m->pos.y - ROW, NUM, ROW), T(gui_scenario_no_sorted));
            else if (from < e->nview)
                (void)aed_move_to(e, from, t->drop);
        }
        return;
    }
    t->going = 0;
    if (!edk_over(k, g->rows) || (k->ed == AF_CELL && nk_input_is_mouse_hovering_rect(&k->ctx->input, k->ed_rect)))
        return;
    col = col_at(t, g, m->pos.x);
    if (row < 0)
        return;
    if (button(t, NK_BUTTON_RIGHT, g->rows)) {
        if ((size_t)row >= e->nview) {
            t->at_new = 1;
            aed_mark_none(e);
        } else if (!aed_marked(e, (size_t)row))
            air_go(t, (size_t)row, col >= 0 && col < AED_COLS ? col : -1, 0);
        else if (col >= 0 && col < AED_COLS)
            e->col = col;
        context(t, nk_rect(m->pos.x, m->pos.y, 1.0f, 1.0f));
        return;
    }
    if (!button(t, NK_BUTTON_LEFT, g->rows))
        return;
    t->back_col = -1;
    t->grab_x = m->pos.x;
    t->grab_y = m->pos.y;
    if ((size_t)row >= e->nview) { /* the empty one, and all that is below */
        int same = t->at_new && t->press_id == 0xfffffffeu && k->f.now - t->press_at < TWICE_S;
        if ((size_t)row == e->nview && col < AED_COLS) {
            t->at_new = 1;
            e->col = col < 0 ? 0 : col;
            t->reveal = 1;
        }
        aed_mark_none(e);
        t->press_id = 0xfffffffeu;
        t->press_at = k->f.now;
        if (same || col < 0)
            edit(t, NULL);
        return;
    }
    if (col < 0) {
        int was = aed_marked(e, (size_t)row);
        t->at_new = 0;
        if (ctrl)
            aed_mark(e, (size_t)row, !was);
        else if (shift || !was) {
            air_go(t, (size_t)row, -1, shift);
            if (!shift)
                aed_mark(e, (size_t)row, 1);
        }
        t->grab = air_id(t, (size_t)row);
        k->hold = AO_ROWS;
        return;
    }
    if (ctrl) {
        if (e->nmark == 0 && !t->at_new && (size_t)row != e->cur)
            aed_mark(e, e->cur, 1);
        t->at_new = 0;
        aed_mark(e, (size_t)row, !aed_marked(e, (size_t)row));
        return;
    }
    {
        unsigned id = air_id(t, (size_t)row);
        int c = col < AED_COLS ? col : e->col, twice = t->press_id == id && t->press_col == c && k->f.now - t->press_at < TWICE_S && !shift;
        air_go(t, (size_t)row, c, shift);
        t->press_id = twice ? 0u : id;
        t->press_col = c;
        t->press_at = k->f.now;
        if (twice)
            edit(t, NULL);
        else
            k->hold = AO_CELLS;
    }
}

/* ---- the table ------------------------------------------------------------------------------------ */

/* The worst problem of a row, or of one of its cells. */
static const sbx_issue *issue_of(const airtab *t, size_t entry, int col)
{
    const sbx_issues *l = &t->e.issues;
    const sbx_issue *best = NULL;
    size_t i;
    for (i = 0; i < l->n; i++)
        if (l->v[i].surface == (int)entry && l->v[i].severity != SBX_INFO && (col < 0 || aed_issue_col(l->v[i].code) == col) &&
            (best == NULL || (l->v[i].severity == SBX_ERROR && best->severity != SBX_ERROR)))
            best = &l->v[i];
    return best;
}

/* right: where the table ends. A column that is only begun there shows what fits. */
static void draw_cell(airtab *t, struct nk_rect q, float right, const char *z, const struct nk_user_font *f, struct nk_color c)
{
    q.w = minf(q.w, right - q.x);
    if (z[0] && q.w > 28.0f)
        edk_label(&t->k, nk_rect(q.x + 7.0f, q.y, q.w - 12.0f, q.h), z, f, c, 0);
}

/* Coordinates in short, as nobody reads five places: the tip and the field have them all. */
static void short_place(const aed *e, const sbx_acdef *d, char *z, size_t cap)
{
    gm_str s;
    if (d == NULL || d->at != SBX_AT_POSITION)
        return;
    gm_str_init(&s, z, cap);
    gm_str_fixed(&s, d->pos.lat, 3);
    gm_str_putc(&s, ' ');
    gm_str_fixed(&s, d->pos.lon, 3);
    if (!sbx_acdef_unsaid(d, SBX_AC_UNSAID_ALT) && (e->apt == NULL || d->alt_ft > e->apt->field_ft + 50.0)) {
        gm_str_putc(&s, ' ');
        gm_str_fixed(&s, d->alt_ft, 0);
        gm_str_puts(&s, " ft");
    }
}

static void draw_row(airtab *t, const grid *g, size_t row, int fixed)
{
    edk *k = &t->k;
    const aed *e = &t->e;
    const gui_fonts *f = k->f.f;
    const sbx_air_entry *x = aed_row(e, row);
    int c, from = fixed ? 0 : 1, to = fixed ? 1 : AED_COLS;
    float right = g->all.x + g->all.w;
    char z[AED_CELL];
    if (x == NULL) { /* the empty one */
        if (fixed)
            draw_cell(t, cell_rect(t, g, row, 0), right, T(gui_scenario_table_new), f->ui, GW_FAINT);
        return;
    }
    if (!x->is_ac) {
        const char *q;
        gm_str h;
        gm_str_init(&h, z, sizeof z);
        for (q = x->text; *q; q++) /* its lines after another */
            if (*q == '\n')
                gm_str_puts(&h, "  /  ");
            else
                gm_str_putc(&h, *q);
        if (!fixed) /* over all columns, and it does not go with them */
            edk_label(k, nk_rect(g->all.x + NUM + 7.0f, cell_rect(t, g, row, 0).y, g->all.w - NUM - 14.0f, ROW), z, f->bold, GW_TEXT, 0);
        return;
    }
    for (c = from; c < to; c++) {
        char full[AED_CELL];
        struct nk_rect q = cell_rect(t, g, row, c);
        const sbx_issue *bad;
        const edk_kept *no;
        if (hidden(t, c) || q.x + q.w < (fixed ? g->all.x : g->fixed) || q.x > g->all.x + g->all.w)
            continue;
        no = k->nkept > 0 ? edk_refused(k, AF_CELL, about_cell(e->id[e->view[row]], c)) : NULL;
        aed_get(e, row, (aed_col)c, z, sizeof z);
        gw_copy(full, sizeof full, z);
        if (c == AED_C_PLACE)
            short_place(e, aed_aircraft(e, row), z, sizeof z);
        draw_cell(t, q, right, no != NULL ? no->text : z, f->ui, no != NULL ? GW_ERR : c == 0 || c == AED_C_PLACE ? GW_TEXT : GW_DIM);
        if (gw_text_w(f->ui, z) > minf(q.w, right - q.x) - 12.0f || strcmp(z, full) != 0)
            edk_tip(k, q, full);
        bad = issue_of(t, e->view[row], c);
        if (bad != NULL || no != NULL) {
            struct nk_color col = no != NULL || bad->severity == SBX_ERROR ? GW_ERR : GW_WARN;
            nk_fill_triangle(k->cv, q.x + q.w - 9.0f, q.y + 1.0f, q.x + q.w - 1.0f, q.y + 1.0f, q.x + q.w - 1.0f, q.y + 9.0f, col);
            nk_stroke_line(k->cv, q.x + 6.0f, q.y + q.h - 3.5f, q.x + q.w - 7.0f, q.y + q.h - 3.5f, 1.0f, faded(col, 150));
            edk_tip(k, q, no != NULL ? no->why : bad->text);
        }
    }
}

static void draw_numbers(airtab *t, const grid *g, size_t row)
{
    edk *k = &t->k;
    const aed *e = &t->e;
    struct nk_rect q = cell_rect(t, g, row, 0);
    const sbx_air_entry *x = aed_row(e, row);
    const sbx_issue *bad = x != NULL ? issue_of(t, e->view[row], -1) : NULL;
    char z[24];
    size_t i, n;
    gm_str s;
    q = nk_rect(g->all.x, q.y, NUM, ROW);
    if (x == NULL) {
        float cx = q.x + NUM / 2.0f, cy = q.y + ROW / 2.0f;
        int over = edk_over(k, q);
        nk_stroke_line(k->cv, cx - 4.0f, cy, cx + 4.0f, cy, 1.5f, over ? GW_TEXT : GW_DIM);
        nk_stroke_line(k->cv, cx, cy - 4.0f, cx, cy + 4.0f, 1.5f, over ? GW_TEXT : GW_DIM);
        edk_tip(k, q, T(gui_scenario_table_new_hint));
        return;
    }
    if (!x->is_ac)
        return;
    gm_str_init(&s, z, sizeof z);
    for (i = 0, n = 0; i <= e->view[row]; i++)
        n += e->d.e[i].is_ac != 0;
    gm_str_u64(&s, (uint64_t)n); /* aircraft: headings have none */
    edk_label(k, nk_rect(q.x, q.y, NUM - 9.0f, ROW), z, k->f.f->small, edk_over(k, q) ? GW_TEXT : GW_FAINT, 1);
    if (bad != NULL) {
        gw_dot(k->cv, q.x + 8.0f, q.y + ROW / 2.0f, 3.0f, bad->severity == SBX_ERROR ? GW_ERR : GW_WARN);
        edk_tip(k, q, bad->text);
    } else
        edk_tip(k, q, T(gui_scenario_table_row_hint));
}

static void draw_head(airtab *t, const grid *g)
{
    edk *k = &t->k;
    const aed *e = &t->e;
    struct nk_rect r = nk_rect(g->all.x, g->all.y, g->all.w, HEAD), clip = k->cv->clip;
    int c, pass;
    nk_fill_rect(k->cv, r, 0.0f, GW_PANEL);
    for (pass = 0; pass < 2; pass++) {
        if (pass == 0)
            nk_push_scissor(k->cv, nk_rect(g->fixed, r.y, r.x + r.w - g->fixed, r.h));
        else
            nk_push_scissor(k->cv, clip);
        for (c = pass ? 0 : 1; c < (pass ? 1 : AED_COLS); c++) {
            struct nk_rect q = cell_rect(t, g, 0, c);
            const char *name = aed_col_name((aed_col)c);
            float room = q.w - 12.0f - (e->sort == c ? 12.0f : 0.0f), end = g->all.x + g->all.w;
            if (hidden(t, c) || q.x > end)
                continue;
            q = nk_rect(q.x, r.y, q.w, HEAD);
            if (q.x + q.w <= end || q.x + 7.0f + gw_text_w(k->f.f->small, name) <= end) /* a name is there or not, never half */
                edk_label(k, nk_rect(q.x + 7.0f, q.y, room, q.h), name, k->f.f->small, e->sort == c ? GW_TEXT : GW_DIM, 0);
            if (e->sort == c) {
                float x = q.x + q.w - 12.0f, y = q.y + HEAD / 2.0f, d = e->sort_down ? 3.0f : -3.0f;
                nk_fill_triangle(k->cv, x - 4.0f, y - d / 1.5f, x + 4.0f, y - d / 1.5f, x, y + d, GW_ACCENT);
            }
            nk_stroke_line(k->cv, q.x + q.w - 0.5f, q.y + 5.0f, q.x + q.w - 0.5f, q.y + q.h - 5.0f, 1.0f, GW_LINE);
        }
    }
    edk_label(k, nk_rect(r.x, r.y, NUM - 9.0f, HEAD), "#", k->f.f->small, e->sort >= 0 ? GW_ACCENT : GW_FAINT, 1);
    if (e->sort >= 0)
        edk_tip(k, nk_rect(r.x, r.y, NUM, HEAD), T(gui_scenario_table_unsort_hint));
    nk_stroke_line(k->cv, r.x, r.y + HEAD - 0.5f, r.x + r.w, r.y + HEAD - 0.5f, 1.0f, GW_LINE);
}

static void draw_field(airtab *t, const grid *g)
{
    edk *k = &t->k;
    aed *e = &t->e;
    unsigned id = (unsigned)((k->ed_about - 1ul) / 32ul);
    int c = (int)((k->ed_about - 1ul) % 32ul);
    size_t row = id == 0 ? e->nview : aed_find_id(e, id);
    struct nk_rect q;
    float w;
    char z[AED_CELL];
    if (row > e->nview || (id != 0 && row == e->nview))
        return; /* gone: the field ends */
    q = cell_rect(t, g, row, c);
    if (q.y + ROW < g->rows.y || q.y > g->rows.y + g->rows.h)
        return;
    z[0] = '\0';
    if (id != 0)
        aed_get(e, row, (aed_col)c, z, sizeof z);
    w = id != 0 && aed_aircraft(e, row) == NULL ? g->all.w - NUM : maxf(q.w, gw_text_w(k->f.f->ui, k->text) + 30.0f);
    w = maxf(w, c == AED_C_ROUTE || c == AED_C_DO || c == AED_C_PLACE ? 200.0f : q.w);
    q.x = maxf(g->all.x + NUM, minf(q.x, g->all.x + g->all.w - minf(w, g->all.w - NUM)));
    q.w = minf(w, g->all.x + g->all.w - q.x);
    k->about = k->ed_about;
    if (id == 0 || aed_aircraft(e, row) != NULL)
        air_suggest(t, (aed_col)c, id != 0 && strcmp(k->text, z) == 0 ? "" : k->text);
    (void)edk_field(k, AF_CELL, q, z, "", EDK_CELL);
    k->about = 0;
}

static void see_cursor(airtab *t, const grid *g)
{
    const aed *e = &t->e;
    size_t row = t->at_new ? e->nview : e->cur;
    float y = ROW * (float)row, x = 0.0f, room = g->all.x + g->all.w - g->fixed;
    int c;
    if (y < t->ty)
        t->ty = y;
    if (y + ROW > t->ty + g->rows.h)
        t->ty = y + ROW - g->rows.h;
    if (e->col > 0) {
        for (c = 1; c < e->col; c++)
            x += t->now[c];
        if (x + t->now[e->col] > t->tx + room) {
            float at = 0.0f, to = x + t->now[e->col] - room;
            for (c = 1; c < e->col && at < to; c++) /* a column is seen as a whole or not at all */
                at += t->now[c];
            t->tx = minf(at < to ? to : at, x);
        }
        if (x < t->tx)
            t->tx = x;
    }
}

static void table(airtab *t, struct nk_rect r)
{
    edk *k = &t->k;
    aed *e = &t->e;
    struct nk_rect clip = k->cv->clip;
    grid g;
    size_t i, first, last;
    int c;
    g.all = nk_rect(r.x, r.y, r.w - BAR, r.h - BAR);
    g.rows = nk_rect(r.x, r.y + HEAD, r.w - BAR, r.h - BAR - HEAD);
    g.fixed = g.all.x + NUM + t->now[0];
    t->cells = g.rows;
    columns(t, g.all.w - NUM);
    head_mouse(t, &g);
    rows_mouse(t, &g);
    columns(t, g.all.w - NUM);
    g.fixed = g.all.x + NUM + t->now[0];
    g.across = 0.0f;
    for (c = 1; c < AED_COLS; c++)
        g.across += t->now[c];
    g.high = ROW * (float)rows_of(t);
    if (t->reveal) {
        see_cursor(t, &g);
        if (t->reveal == 2 && !t->at_new)
            air_see(t, e->cur, 0);
        t->reveal = 0;
    }
    nk_fill_rect(k->cv, r, 0.0f, GW_BG);
    edk_scroll(k, AO_VBAR, nk_rect(r.x + r.w - BAR, g.rows.y, BAR - 1.0f, g.rows.h), 0, g.high, g.rows.h, &t->ty);
    edk_scroll(k, AO_HBAR, nk_rect(g.fixed, r.y + r.h - BAR, g.all.x + g.all.w - g.fixed, BAR - 1.0f), 1, g.across, g.all.x + g.all.w - g.fixed,
               &t->tx);
    first = (size_t)(t->ty / ROW);
    last = first + (size_t)(g.rows.h / ROW) + 2u;
    last = last < rows_of(t) ? last : rows_of(t);
    nk_push_scissor(k->cv, g.rows);
    for (i = first; i < last; i++) { /* what is chosen, and lines between rows */
        struct nk_rect q = cell_rect(t, &g, i, 0);
        q = nk_rect(g.all.x, q.y, g.all.w, ROW);
        if (i < e->nview && !e->d.e[e->view[i]].is_ac)
            nk_fill_rect(k->cv, q, 0.0f, GW_CARD);
        if (aed_marked(e, i))
            nk_fill_rect(k->cv, q, 0.0f, faded(GW_ACCENT_DIM, 190));
        else if (i == (t->at_new ? e->nview : e->cur))
            nk_fill_rect(k->cv, q, 0.0f, GW_HOVER);
        nk_stroke_line(k->cv, q.x, q.y + ROW - 0.5f, q.x + q.w, q.y + ROW - 0.5f, 1.0f, faded(GW_LINE, 120));
    }
    nk_push_scissor(k->cv, nk_rect(g.fixed, g.rows.y, g.all.x + g.all.w - g.fixed, g.rows.h));
    for (i = first; i < last; i++)
        if (i >= e->nview || e->d.e[e->view[i]].is_ac)
            draw_row(t, &g, i, 0);
    nk_push_scissor(k->cv, g.rows);
    for (i = first; i < last; i++) {
        if (i < e->nview && !e->d.e[e->view[i]].is_ac)
            draw_row(t, &g, i, 0);
        draw_row(t, &g, i, 1);
        draw_numbers(t, &g, i);
    }
    nk_stroke_line(k->cv, g.all.x + NUM - 0.5f, g.rows.y, g.all.x + NUM - 0.5f, g.rows.y + g.rows.h, 1.0f, GW_LINE);
    { /* the cursor */
        size_t row = t->at_new ? e->nview : e->cur;
        struct nk_rect q = cell_rect(t, &g, row, e->col);
        if (!t->at_new && row < e->nview && !e->d.e[e->view[row]].is_ac)
            q = nk_rect(g.all.x + NUM, q.y, g.all.w - NUM, ROW);
        else if (e->col > 0)
            nk_push_scissor(k->cv, nk_rect(g.fixed, g.rows.y, g.all.x + g.all.w - g.fixed, g.rows.h));
        if (row <= e->nview && k->ed != AF_CELL)
            nk_stroke_rect(k->cv, nk_rect(q.x, q.y, q.w - 1.0f, ROW - 1.0f), 2.0f, 1.5f, GW_ACCENT);
        nk_push_scissor(k->cv, g.rows);
        t->cursor.x = maxf(g.rows.x, minf(q.x, g.rows.x + g.rows.w - 40.0f));
        t->cursor.y = maxf(g.rows.y, minf(q.y, g.rows.y + g.rows.h - ROW));
        t->cursor.w = minf(q.w, g.rows.x + g.rows.w - t->cursor.x);
        t->cursor.h = ROW;
    }
    if (t->going && e->sort < 0) {
        float y = g.rows.y + ROW * (float)t->drop - t->ty;
        nk_fill_rect(k->cv, nk_rect(g.all.x, y - 1.5f, g.all.w, 3.0f), 1.5f, GW_ACCENT);
    }
    nk_push_scissor(k->cv, clip);
    draw_head(t, &g);
    nk_push_scissor(k->cv, g.rows);
    if (k->ed == AF_CELL)
        draw_field(t, &g);
    nk_push_scissor(k->cv, clip);
}

/* ---- the time line ----------------------------------------------------------------------------------- */

#define CHIP_H 21.0f
#define CHIP_W 74.0f
#define LANE 25.0f
#define START_W 176.0f

static const int SPAN[] = {600, 900, 1200, 1800, 2700, 3600, 5400, 7200, 10800, 14400, 21600, 43200, 86400};

static long span_of(const airtab *t)
{
    long most = 0;
    size_t i;
    for (i = 0; i < t->e.d.n; i++)
        if (t->e.d.e[i].is_ac && t->e.d.e[i].ac.delay_s > most)
            most = t->e.d.e[i].ac.delay_s;
    most += most / 6;
    for (i = 0; i + 1u < sizeof SPAN / sizeof SPAN[0] && SPAN[i] < most; i++)
        ;
    return SPAN[i] < 1800 ? 1800 : SPAN[i];
}

typedef struct {
    size_t entry;
    int at;
} due;

static int by_time(const void *a, const void *b)
{
    const due *x = a, *y = b;
    return x->at != y->at ? (x->at < y->at ? -1 : 1) : x->entry < y->entry ? -1 : 1;
}

static void chip(airtab *t, struct nk_rect q, size_t row, const char *tip)
{
    edk *k = &t->k;
    const sbx_acdef *d = aed_aircraft(&t->e, row);
    int on = aed_marked(&t->e, row) || (row == t->e.cur && t->e.nmark == 0 && !t->at_new), over = edk_over(k, q);
    if (d == NULL)
        return;
    nk_fill_rect(k->cv, q, 4.0f, on ? GW_ACCENT_DIM : over ? GW_HOVER : GW_CARD);
    nk_stroke_rect(k->cv, q, 4.0f, 1.0f, on ? GW_ACCENT : GW_LINE);
    nk_fill_rect(k->cv, nk_rect(q.x + 3.0f, q.y + 4.0f, 3.0f, q.h - 8.0f), 1.0f, d->at == SBX_AT_PARKING ? GW_OK : GW_ACCENT);
    edk_label(k, nk_rect(q.x + 10.0f, q.y, q.w - 14.0f, q.h), d->callsign, k->f.f->small, GW_TEXT, 0);
    if (over)
        edk_tip(k, q, tip);
}

static void chip_tip(const airtab *t, size_t row, char *out, size_t cap)
{
    const sbx_acdef *d = aed_aircraft(&t->e, row);
    char at[64], after[64];
    if (cap > 0)
        out[0] = '\0';
    if (d == NULL)
        return;
    aed_put_place(d, at, sizeof at);
    aed_put_time(d->delay_s, after, sizeof after);
    if (d->delay_s)
        (void)text_snprintf(out, cap, T(gui_scenario_times_joins_after), d->callsign, d->type, at, after);
    else
        (void)text_snprintf(out, cap, T(gui_scenario_times_from_start), d->callsign, d->type, at);
}

static void times(airtab *t, struct nk_rect r)
{
    edk *k = &t->k;
    aed *e = &t->e;
    struct nk_mouse *m = &k->ctx->input.mouse;
    struct nk_rect clip = k->cv->clip, body = nk_rect(r.x, r.y + HEAD, r.w - BAR, r.h - HEAD), axis = nk_rect(r.x + START_W, r.y, r.w - BAR - START_W, HEAD);
    long span = t->chip ? t->chip_span : span_of(t);
    double per = (double)(axis.w - CHIP_W - 14.0f) / (double)span;
    long tick = span <= 1800 ? 300 : span <= 3600 ? 600 : span <= 10800 ? 1800 : span <= 21600 ? 3600 : 7200, s;
    due *v = malloc((e->d.n + 1u) * sizeof *v);
    size_t i, n = 0, nstart = 0, lanes = 0, start_cols = 2u;
    float *ends = calloc(e->d.n + 1u, sizeof *ends), high, x0 = axis.x + 8.0f;
    size_t *rows = malloc((e->d.n + 1u) * sizeof *rows); /* of each entry, in the view */
    char z[160];
    int down = m->buttons[NK_BUTTON_LEFT].down != 0;
    size_t hit = (size_t)-1;
    t->cells = body;
    if (e->d.n + 1u > t->lane_cap) {
        int *p = realloc(t->lane, (e->d.n + 1u) * sizeof *p);
        if (p != NULL) {
            t->lane = p;
            t->lane_cap = e->d.n + 1u;
        }
    }
    if (v == NULL || ends == NULL || rows == NULL || t->lane_cap < e->d.n + 1u)
        goto out;
    for (i = 0; i < e->d.n; i++)
        rows[i] = e->nview;
    for (i = 0; i < e->nview; i++)
        rows[e->view[i]] = i;
    if (t->chip && k->hold == AO_CHIP) { /* dragged: the time under it, in steps of half a minute */
        size_t row = aed_find_id(e, t->chip);
        float dx = m->pos.x - t->grab_x;
        if (fabsf(dx) > 3.0f)
            t->chip_moved = 1;
        if (t->chip_moved && row < e->nview) {
            double at = t->chip_from == 0 ? ((double)m->pos.x - (double)x0) / per : (double)t->chip_from + (double)dx / per;
            int fine = k->ctx->input.keyboard.keys[NK_KEY_CTRL].down != 0, to = m->pos.x < axis.x ? 0 : (int)(at < 0.0 ? 0.0 : at);
            to = fine ? to : (to + 15) / 30 * 30;
            (void)aed_shift_time(e, row, to);
            k->again = 1; /* the panel and the map were drawn before */
        }
        if (!down) {
            t->chip = 0;
            aed_seal(e);
        }
    } else if (t->chip) {
        t->chip = 0;
        aed_seal(e);
    }
    for (i = 0; i < e->d.n; i++) {
        if (!e->d.e[i].is_ac)
            continue;
        v[n].entry = i;
        v[n++].at = e->d.e[i].ac.delay_s;
    }
    qsort(v, n, sizeof *v, by_time);
    for (i = 0; i < n; i++) { /* the first lane that is free; while one is dragged all stay in theirs */
        size_t l;
        float x = x0 + (float)((double)v[i].at * per);
        if (v[i].at == 0) {
            nstart++;
            if (!t->chip)
                t->lane[v[i].entry] = -1;
            continue;
        }
        if (t->chip && t->lane[v[i].entry] >= 0)
            l = (size_t)t->lane[v[i].entry];
        else {
            for (l = 0; l < lanes && ends[l] > x; l++)
                ;
            if (!t->chip)
                t->lane[v[i].entry] = (int)l;
        }
        if (l + 1u > lanes)
            lanes = l + 1u;
        ends[l] = x + CHIP_W + 4.0f;
    }
    high = maxf((float)((nstart + start_cols - 1u) / start_cols), (float)lanes) * LANE + 12.0f;
    nk_fill_rect(k->cv, r, 0.0f, GW_BG);
    if (edk_over(k, body) && m->scroll_delta.y != 0.0f) {
        t->ly -= m->scroll_delta.y * LANE;
        m->scroll_delta.y = 0.0f;
    }
    edk_scroll(k, AO_LVBAR, nk_rect(r.x + r.w - BAR, body.y, BAR - 1.0f, body.h), 0, high, body.h, &t->ly);
    nk_fill_rect(k->cv, nk_rect(r.x, r.y, r.w, HEAD), 0.0f, GW_PANEL);
    (void)text_snprintf(z, sizeof z, T(gui_scenario_times_at_start), (int)nstart);
    edk_label(k, nk_rect(r.x + 10.0f, r.y, START_W - 16.0f, HEAD), z, k->f.f->small, GW_DIM, 0);
    nk_push_scissor(k->cv, nk_rect(axis.x, r.y, axis.w, r.h));
    for (s = 0; s <= span; s += tick) {
        float x = whole(x0 + (float)((double)s * per)) + 0.5f;
        (void)text_snprintf(z, sizeof z, T(gui_scenario_times_minutes), (int)(s / 60));
        nk_stroke_line(k->cv, x, r.y + HEAD - 5.0f, x, r.y + r.h, 1.0f, faded(GW_LINE, 140));
        edk_label(k, nk_rect(x + 4.0f, r.y, 60.0f, HEAD), z, k->f.f->small, GW_DIM, 0);
    }
    nk_push_scissor(k->cv, body);
    nk_stroke_line(k->cv, axis.x - 0.5f, body.y, axis.x - 0.5f, body.y + body.h, 1.0f, GW_LINE);
    nstart = 0;
    for (i = 0; i < n; i++) {
        struct nk_rect q;
        size_t row = rows[v[i].entry];
        int l = t->lane[v[i].entry];
        char tip[400];
        if (v[i].at == 0) {
            q = nk_rect(r.x + 8.0f + (CHIP_W + 6.0f) * (float)(nstart % start_cols), body.y + 6.0f + LANE * (float)(nstart / start_cols) - t->ly, CHIP_W, CHIP_H);
            nstart++;
        } else
            q = nk_rect(whole(x0 + (float)((double)v[i].at * per)), body.y + 6.0f + LANE * (float)(l < 0 ? 0 : l) - t->ly, CHIP_W, CHIP_H);
        if (t->chip && t->chip_moved && row == aed_find_id(e, t->chip) && l < 0 && v[i].at > 0)
            q.y = maxf(body.y + 2.0f, minf(m->pos.y - CHIP_H / 2.0f, body.y + body.h - CHIP_H - 2.0f));
        if (q.y > body.y + body.h || q.y + q.h < body.y)
            continue;
        chip_tip(t, row, tip, sizeof tip);
        chip(t, q, row, tip);
        if (edk_over(k, q))
            hit = row;
    }
    nk_push_scissor(k->cv, clip);
    if (t->chip && t->chip_moved) { /* the time it would get, at the axis */
        const sbx_acdef *d = aed_aircraft(e, aed_find_id(e, t->chip));
        if (d != NULL) {
            float x = d->delay_s ? x0 + (float)((double)d->delay_s * per) : r.x + 100.0f, w;
            aed_put_time(d->delay_s, z, sizeof z);
            if (d->delay_s == 0)
                gw_copy(z, sizeof z, T(gui_scenario_times_to_start));
            w = gw_text_w(k->f.f->bold, z) + 14.0f;
            nk_fill_rect(k->cv, nk_rect(whole(x), r.y + 2.0f, w, HEAD - 4.0f), 4.0f, GW_ACCENT_DIM);
            edk_label(k, nk_rect(whole(x) + 7.0f, r.y, w, HEAD), z, k->f.f->bold, GW_TEXT, 0);
        }
    }
    nk_stroke_line(k->cv, r.x, r.y + HEAD - 0.5f, r.x + r.w, r.y + HEAD - 0.5f, 1.0f, GW_LINE);
    if (n == 0)
        edk_label(k, nk_rect(axis.x + 16.0f, body.y + 10.0f, axis.w - 32.0f, 20.0f), T(gui_scenario_times_empty), k->f.f->ui, GW_DIM, 0);
    if (button(t, NK_BUTTON_LEFT, body) || button(t, NK_BUTTON_RIGHT, body)) {
        int left = button(t, NK_BUTTON_LEFT, body), shift = air_shift(t), ctrl = k->ctx->input.keyboard.keys[NK_KEY_CTRL].down != 0;
        if (hit < e->nview) {
            t->at_new = 0;
            if (left && (shift || ctrl)) {
                if (e->nmark == 0)
                    aed_mark(e, e->cur, 1);
                aed_mark(e, hit, !aed_marked(e, hit));
            } else if (!aed_marked(e, hit))
                air_go(t, hit, -1, 0);
            else
                e->cur = hit;
            if (left && !shift && !ctrl) {
                t->chip = air_id(t, hit);
                t->chip_moved = 0;
                t->chip_from = aed_aircraft(e, hit)->delay_s;
                t->chip_span = span;
                t->grab_x = m->pos.x;
                k->hold = AO_CHIP;
            } else if (!left)
                context(t, nk_rect(m->pos.x, m->pos.y, 1.0f, 1.0f));
        } else if (left)
            aed_mark_none(e);
    }
out:
    free(v);
    free(ends);
    free(rows);
}

/* ---- the strip above them ------------------------------------------------------------------------------- */

void air_low(airtab *t, struct nk_rect r)
{
    static const text_ref DO[4] = {TR(gui_scenario_table_fill), TR(gui_scenario_table_duplicate), TR(gui_scenario_table_delete), TR(gui_scenario_table_more)};
    const char *const LOW[] = {T(gui_scenario_table_table), T(gui_scenario_table_time_line)};
    edk *k = &t->k;
    const aed *e = &t->e;
    struct nk_rect s = nk_rect(r.x, r.y, r.w, STRIP), q;
    const char *typed;
    float x = s.x + GW_EDGE, y = s.y + 4.0f, h = 28.0f, right = s.x + s.w - GW_EDGE, low_w = r.w >= 700.0f ? 168.0f : 144.0f, bw = 0.0f, count_w = r.w >= 700.0f ? 120.0f : 0.0f;
    int i, any, many;
    char z[160];
    i = edk_picked(k, AO_CONTEXT);
    i = i > 0 ? i : edk_picked(k, AO_HEAD);
    if (i == AM_EDIT) {
        t->low = AIR_TABLE;
        edit(t, NULL);
    } else if (i > 0)
        air_do(t, i, t->low == AIR_TABLE ? t->cursor : s);
    any = !t->at_new && e->cur < e->nview;
    many = e->nmark > 1;
    nk_fill_rect(k->cv, s, 0.0f, GW_PANEL);
    nk_stroke_line(k->cv, s.x, s.y + STRIP - 0.5f, s.x + s.w, s.y + STRIP - 0.5f, 1.0f, GW_LINE);
    for (i = 0; i < 2; i++)
        low_w = maxf(low_w, 2.0f * whole(gw_text_w(k->f.f->ui, LOW[i]) + 12.0f));
    low_w = minf(low_w, whole(r.w * 0.36f));
    i = edk_choices(k, nk_rect(x, y, low_w, h), LOW, 2, t->low);
    if (i >= 0) {
        t->low = i;
        t->reveal = 1;
        sbw_conf_set(t->w, "air.low", i ? "times" : "table");
    }
    x += low_w + EDK_GAP;
    for (i = 0; i < 4; i++) /* they are as wide as each other */
        bw = maxf(bw, gw_text_w(k->f.f->ui, text_get(text_lang_now, DO[i])) + (i == 3 ? 34.0f : 20.0f));
    bw = minf(bw, whole((right - x - 60.0f) / 4.0f - EDK_GAP)); /* and leave room to search */
    /* What is typed in the search is looked for as it is typed. */
    typed = edk_typing(k, AF_FIND);
    if (typed != NULL && strcmp(typed, t->find) != 0) {
        gw_copy(t->find, sizeof t->find, typed);
        if (e->cur > 0)
            t->e.cur--; /* the row it is in counts too */
        if (!aed_search(&t->e, t->find, 0) && e->cur + 1u < e->nview)
            t->e.cur++;
        t->at_new = 0;
        t->reveal = 2;
    }
    k->about = 0;
    (void)edk_field(k, AF_FIND, nk_rect(x, y, minf(116.0f, right - 4.0f * (bw + EDK_GAP) - x), h), t->find, T(gui_scenario_table_find), 0);
    x += 116.0f + EDK_GAP;
    if (count_w > 0.0f) {
        const int n = many ? (int)air_chosen(t) : (int)aed_count(e);
        (void)text_snprintf(z, sizeof z, many ? TN(gui_scenario_table_chosen, n) : TN(gui_scenario_table_aircraft, n), n);
        edk_label(k, nk_rect(x + 4.0f, y, count_w - 8.0f, h), z, k->f.f->small, many ? GW_ACCENT : GW_DIM, 0);
    }
    right -= bw;
    q = nk_rect(right, y, bw, h);
    if (edk_drop_button(k, q, T(gui_scenario_table_more), EDK_PLAIN, 1, T(gui_scenario_table_more_hint)))
        context(t, q);
    right -= bw + EDK_GAP;
    q = nk_rect(right, y, bw, h);
    if (edk_button(k, q, T(gui_scenario_table_delete), EDK_PLAIN, any, any ? T(gui_scenario_table_delete_hint) : T(gui_scenario_table_choose_row)))
        air_do(t, AM_DELETE, q);
    right -= bw + EDK_GAP;
    q = nk_rect(right, y, bw, h);
    if (edk_button(k, q, T(gui_scenario_table_duplicate), EDK_PLAIN, any, any ? T(gui_scenario_table_duplicate_hint) : T(gui_scenario_table_choose_row)))
        air_do(t, AM_DUPLICATE, q);
    right -= bw + EDK_GAP;
    q = nk_rect(right, y, bw, h);
    if (edk_button(k, q, T(gui_scenario_table_fill), EDK_PLAIN, many && t->low == AIR_TABLE,
                   many ? T(gui_scenario_table_fill_hint)
                        : T(gui_scenario_table_fill_none)))
        air_do(t, AM_FILL, q);
    q = nk_rect(r.x, r.y + STRIP, r.w, r.h - STRIP);
    if (t->low == AIR_TABLE)
        table(t, q);
    else {
        times(t, q);
        if (t->reveal) {
            if (t->reveal == 2 && !t->at_new)
                air_see(t, e->cur, 0);
            t->reveal = 0;
        }
    }
}

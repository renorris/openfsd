/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The scenario editor's screen, used like a person does (bench.h). */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "bench.h"
#include "desk.h"
#include "gui/fetch.h"
#include "gui/input.h"
#include "gui/sbxeds.h"
#include "gui/ui_sbxair.h"
#include "sbxui.h"
#include "sweatbox/native.h"
#include "text/gui.h"
#include "text/sweatbox.h"

static const char *shots;
static char dir[400];
static char made[400]; /* a text with its values put in */
#define TEXT(...) ((void)text_snprintf(made, sizeof made, __VA_ARGS__), made)
static int others_text; /* names in it are not the test's: they may be too long */

/* Texts that end in dots, but for cells of a column that only begins at the end of the table. */
static int dots(void)
{
    const struct nk_rect c = ((const airtab *)sbw_tab_state(bn_w, SBW_SCENARIO))->cells;
    const float right = c.x + c.w;
    bn_text t;
    int i, n = 0;
    for (i = 0; bn_find("\xe2\x80\xa6", 0, i, &t); i++) {
        if (t.r.y >= c.y && t.r.y < c.y + c.h && t.r.x < right && t.r.x + t.r.w > right - 24.0f)
            continue;
        if (strcmp(t.text, T(gui_edit_server_loading)) == 0 || strcmp(t.text, T(gui_edit_server_saving)) == 0)
            continue; /* these have dots of their own */
        fprintf(stderr, "ends in dots: \"%s\" at %.0f,%.0f\n", t.text, (double)t.r.x, (double)t.r.y);
        n++;
    }
    return n;
}

static void shot(const char *name)
{
    char z[600];
    CHECK(bn_cut_text() == 0);
    CHECK(editor_in_line(T(gui_scenario_begin_title)));
    CHECK(sbx_air_kit(sbw_tab_state(bn_w, SBW_SCENARIO))->unsaid == 0); /* every grey button says why */
    if (!others_text)
        CHECK(dots() == 0);
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%s/air-%s.png", shots, name);
    (void)bn_shot(z);
}

/* The first words of a text: a long one is drawn in lines, each a text of its own. */
static const char *first(const char *z, int words)
{
    static char kept[200];
    size_t n = 0;
    while (z[n] && n + 1u < sizeof kept && (z[n] != ' ' || --words > 0))
        n++;
    memcpy(kept, z, n);
    kept[n] = '\0';
    return kept;
}

static const aed *model(void) { return sbx_air_model(sbw_tab_state(bn_w, SBW_SCENARIO)); }

/* A cell of the row of a callsign, or of the nth row. */
static const char *cell_of(size_t row, aed_col c)
{
    static char kept[4][AED_CELL]; /* some of them, to compare */
    static int next;
    char *z = kept[next++ % 4];
    z[0] = '\0';
    aed_get(model(), row, c, z, AED_CELL);
    return z;
}

static size_t row_of(const char *callsign)
{
    size_t i;
    for (i = 0; i < model()->nview; i++) {
        const sbx_acdef *d = aed_aircraft(model(), i);
        if (d != NULL && strcmp(d->callsign, callsign) == 0)
            return i;
    }
    return model()->nview;
}

/* A new scenario for EIZZ, which is open in the Airport tab. */
static void begin_eizz(int w, int h, float scale)
{
    buf b;
    bn_open(w, h, scale, "");
    buf_init(&b, SBX_FILE_MAX);
    CHECK(sbx_airport_write(desk_apt(1), &b) == 0);
    sbw_open_text(bn_w, SBW_AIRPORT, "EIZZ", buf_slice(&b));
    buf_free(&b);
    bn_wait(0.3);
    sbw_go(bn_w, SBW_SCENARIO);
    bn_wait(0.2);
    CHECK(bn_click_on(T(gui_scenario_begin_new_button)));
    bn_wait(0.3);
    CHECK(model()->apt != NULL && strcmp(model()->apt->icao, "EIZZ") == 0);
    CHECK(strcmp(model()->head.airport, "EIZZ") == 0);
}

static void row(const char *const *cells)
{
    for (; *cells != NULL; cells++) {
        if ((*cells)[0])
            bn_type(*cells);
        bn_key(cells[1] != NULL ? NK_KEY_TAB : NK_KEY_ENTER);
    }
}

/* With the keyboard alone: a scenario is typed, row after row. */
static void by_keyboard(void)
{
    static const char *const R1[] = {"EIN101", "A320", "104", "IFR", "", "EGLL", "FL240", "PESIT UN16", NULL},
                      *const R2[] = {"RYR22", "B738", "final 28R 8", "IFR", "LEMD", "EIZZ", NULL}, *const R3[] = {"EIABC", "C172", "GA2", "VFR", NULL};
    char z[600];
    bn_open(1360, 860, 1.0f, "");
    sbw_go(bn_w, SBW_SCENARIO);
    bn_frames(3);
    shot("begin");
    bn_close();
    begin_eizz(1360, 860, 1.0f);
    shot("new-1");
    row(R1);
    shot("new-2");
    row(R2);
    row(R3);
    bn_wait(0.5);
    shot("new-3");
    CHECK(aed_count(model()) == 3);
    CHECK(strcmp(cell_of(0, AED_C_RULES), "IFR") == 0);
    CHECK(strcmp(cell_of(0, AED_C_CALLSIGN), "EIN101") == 0);
    CHECK(strcmp(cell_of(0, AED_C_PLACE), "104") == 0);
    CHECK(strcmp(cell_of(1, AED_C_PLACE), "final 28R 8 NM") == 0);
    CHECK(strcmp(cell_of(1, AED_C_ARR), "EIZZ") == 0);
    CHECK(strcmp(cell_of(2, AED_C_RULES), "VFR") == 0);
    CHECK(row_of("EIABC") == 2);
    snprintf(z, sizeof z, "%s", cell_of(2, AED_C_PLACE));
    CHECK(strcmp(z, "GA2") == 0);
    bn_type("b");
    CHECK(!bn_sees(first(T(gui_scenario_why_callsign), 4))); /* it is only begun */
    shot("new-4-typing");
    bn_wait(1.0);
    CHECK(bn_sees(first(T(gui_scenario_why_callsign), 4)));
    shot("new-5-wrong");
    bn_chord(GK_ESC, 0);
    bn_close();
}

/* A place, in feet from the middle of EIZZ, on the screen. */
static void at(double east, double north, float *x, float *y)
{
    const sbc *c = sbx_air_map(sbw_tab_state(bn_w, SBW_SCENARIO));
    double px, py;
    sbv_screen(sbc_view(c), sbc_xy(c, desk_at(east, north)), &px, &py);
    *x = (float)px;
    *y = (float)py;
}

static int read_air(const char *name, sbx_air *a, sbx_format *fmt)
{
    char z[600];
    buf b;
    int rc;
    snprintf(z, sizeof z, "%s/%s", dir, name);
    buf_init(&b, SBX_FILE_MAX);
    rc = gft_read(z, SBX_FILE_MAX, &b) == 0 && sbx_scenario_read(buf_slice(&b), a, NULL, fmt) == 0 ? 0 : -1;
    buf_free(&b);
    return rc;
}

static void write_in(const char *name, const char *p, size_t n)
{
    char z[600];
    FILE *f;
    snprintf(z, sizeof z, "%s/%s", dir, name);
    f = fopen(z, "wb");
    CHECK(f != NULL);
    if (f != NULL) {
        CHECK(fwrite(p, 1, n, f) == n);
        fclose(f);
    }
}

static int same(const sbx_air *a, const sbx_air *b)
{
    buf x, y;
    int rc;
    buf_init(&x, SBX_FILE_MAX);
    buf_init(&y, SBX_FILE_MAX);
    rc = sbx_scenario_write(a, &x) == 0 && sbx_scenario_write(b, &y) == 0 && x.len == y.len && memcmp(x.p, y.p, x.len) == 0;
    if (!rc && x.len < 4000u && y.len < 4000u)
        fprintf(stderr, "%.*s\n---- and ----\n%.*s\n", (int)x.len, x.p, (int)y.len, y.p);
    buf_free(&x);
    buf_free(&y);
    return rc;
}

/* A file by hand, in TWRTrainer's format, with its airport beside it: opened, its places named, changed, saved, and
 * read again. The original stays as it is. */
static void open_change_save(void)
{
    static const char AIR[] = "; Evening rush\r\n; for students at S1\r\n"
                              "EIN12:A320:J:I:EIZZ:EGLL:24000:PESIT UN16:/v/:2000:N:53.41672:-6.27984:240:0:273\r\n"
                              "\r\n; arrivals\r\n"
                              "RYR9:B738:J:I:LEMD:EIZZ:36000:DCT:/v/:2000:N:53.42500:-5.98000:2900:170:280\r\n";
    char z[600];
    buf b;
    sbx_air a, d;
    sbx_format fmt = SBX_FMT_UNKNOWN;
    float x, y, x1, y1;
    buf_init(&b, SBX_FILE_MAX);
    CHECK(sbx_airport_write(desk_apt(1), &b) == 0);
    write_in("EIZZ.airport.json", b.p, b.len);
    buf_free(&b);
    write_in("evening.air", AIR, sizeof AIR - 1u);
    snprintf(z, sizeof z, "%s/sweatbox.conf", dir);
    bn_open(1360, 860, 1.0f, z);
    snprintf(z, sizeof z, "%s/evening.air", dir);
    sbw_drop(bn_w, z);
    bn_wait(0.5);
    CHECK(sbw_tab_shown(bn_w) == SBW_SCENARIO);
    CHECK(aed_count(model()) == 2 && model()->d.n == 4);
    CHECK(model()->apt != NULL); /* found beside it, by where the flights go */
    CHECK(!aed_dirty(model()));
    shot("open-1");
    /* moved to another stand with the mouse */
    at(-2050, -1200 + 220 * 4, &x1, &y1);
    {
        const sbc *c = sbx_air_map(sbw_tab_state(bn_w, SBW_SCENARIO));
        double px, py;
        const sbx_acdef *w = aed_aircraft(model(), row_of("EIN12"));
        sbv_screen(sbc_view(c), sbc_xy(c, w->pos), &px, &py);
        x = (float)px;
        y = (float)py;
    }
    bn_move(x, y);
    bn_press(NK_BUTTON_LEFT, 1);
    bn_frames(2);
    bn_move((x + x1) / 2.0f, (y + y1) / 2.0f);
    bn_frames(2);
    bn_move(x1, y1);
    bn_frames(2);
    shot("open-2-dragged");
    bn_press(NK_BUTTON_LEFT, 0);
    bn_frames(0);
    CHECK(strcmp(cell_of(row_of("EIN12"), AED_C_PLACE), "105") == 0);
    CHECK(bn_count("1 change") == 1);
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(!aed_dirty(model()));
    bn_key(NK_KEY_TEXT_REDO);
    bn_chord('S', GK_MOD_CMD);
    bn_wait(0.2);
    shot("open-3-save");
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    snprintf(z, sizeof z, "%s/evening", dir);
    bn_type(z);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.3);
    CHECK(!aed_dirty(model()));
    CHECK(bn_count("evening.scenario.json") == 1 && bn_count("saved") == 1);
    CHECK(read_air("evening.scenario.json", &a, &fmt) == 0 && fmt == SBX_FMT_SCENARIO);
    CHECK(aed_document(model(), &d) == 0);
    CHECK(strcmp(a.airport, "EIZZ") == 0);
    memcpy(d.airport, a.airport, sizeof d.airport); /* the one place it says so: the file */
    CHECK(same(&a, &d));
    CHECK(a.n == 4 && !a.e[0].is_ac && strstr(a.e[0].text, "Evening rush") != NULL && a.e[1].is_ac && strcmp(a.e[1].ac.at_name, "105") == 0);
    sbx_air_free(&a);
    sbx_air_free(&d);
    CHECK(read_air("evening.air", &a, &fmt) == 0 && fmt == SBX_FMT_AIR && a.e[1].ac.at == SBX_AT_POSITION);
    sbx_air_free(&a);
    bn_close();
}

/* Where a cell is on the screen. */
static airtab *tab(void) { return sbw_tab_state(bn_w, SBW_SCENARIO); }

static void click_cell(size_t r, aed_col c)
{
    const airtab *t = tab();
    float x, y = 0.0f;
    int i;
    for (i = 0; i < 40; i++) { /* as people do: with the wheel until it is seen */
        y = t->cells.y + 24.0f * (float)r + 12.0f - t->ty;
        if (y > t->cells.y + 8.0f && y < t->cells.y + t->cells.h - 8.0f)
            break;
        bn_move(t->cells.x + 100.0f, t->cells.y + t->cells.h / 2.0f);
        bn_wheel(y < t->cells.y + 8.0f ? 1.0f : -1.0f);
        bn_frames(2);
    }
    CHECK(i < 40);
    x = t->cells.x + 40.0f - (c == AED_C_CALLSIGN ? 0.0f : t->tx);
    for (i = 0; i < (int)c; i++)
        x += t->now[i];
    CHECK(x > t->cells.x + 39.0f && x + 10.0f < t->cells.x + t->cells.w);
    bn_click(x + 10.0f, y);
    bn_wait(0.6); /* the next click is another one */
}

static void rows_down(int n) /* chosen with Shift */
{
    bn_hold(NK_KEY_SHIFT, 1);
    for (; n > 0; n--)
        bn_key(NK_KEY_DOWN);
    bn_hold(NK_KEY_SHIFT, 0);
}

/* A scenario of 25 aircraft as an instructor makes it: with the keyboard alone. */
static void twenty_five(void)
{
    static const char *const D1[] = {"EIN101", "A320", "101", "IFR", "", "EGLL", "FL240", "PESIT UN16", NULL},
                      *const A1[] = {"RYR500", "B738", "final 28R 8", "IFR", "LEMD", "EIZZ", "FL360", "DCT", NULL};
    sbx_air was, now;
    size_t i;
    int n;
    begin_eizz(1360, 860, 1.0f);
    row(D1);
    bn_key(NK_KEY_UP);
    for (i = 0; i < 9; i++) /* nine more like it, each on the next stand */
        bn_chord('D', GK_MOD_CMD);
    CHECK(aed_count(model()) == 10);
    for (i = 0; i < 10; i++) {
        size_t j;
        CHECK(strcmp(cell_of(i, AED_C_TYPE), "A320") == 0 && cell_of(i, AED_C_PLACE)[0] != '\0');
        for (j = 0; j < i; j++) {
            char a[AED_CELL], b[AED_CELL];
            snprintf(a, sizeof a, "%s", cell_of(i, AED_C_PLACE));
            snprintf(b, sizeof b, "%s", cell_of(j, AED_C_PLACE));
            CHECK(strcmp(a, b) != 0);
            snprintf(a, sizeof a, "%s", cell_of(i, AED_C_CALLSIGN));
            snprintf(b, sizeof b, "%s", cell_of(j, AED_C_CALLSIGN));
            CHECK(strcmp(a, b) != 0);
        }
    }
    /* the arrivals below them */
    while (!tab()->at_new)
        bn_key(NK_KEY_DOWN);
    bn_key(NK_KEY_TEXT_LINE_START);
    row(A1);
    bn_key(NK_KEY_UP);
    for (i = 0; i < 14; i++)
        bn_chord('D', GK_MOD_CMD);
    CHECK(aed_count(model()) == 25);
    if (aed_count(model()) != 25) {
        for (i = 0; i < model()->nview; i++)
            fprintf(stderr, "%s %s %s\n", cell_of(i, AED_C_CALLSIGN), cell_of(i, AED_C_TYPE), cell_of(i, AED_C_PLACE));
        return;
    }
    for (i = 11; i < 25; i++) /* one behind the other */
        CHECK(aed_aircraft(model(), i)->at_nm - aed_aircraft(model(), i - 1u)->at_nm >= 2.0);
    shot("25-1");
    /* the types of the first five: typed once, filled down */
    bn_key(NK_KEY_SCROLL_UP);
    bn_key(NK_KEY_SCROLL_UP);
    bn_key(NK_KEY_SCROLL_UP);
    bn_key(NK_KEY_SCROLL_UP);
    CHECK(model()->cur == 0);
    bn_key(NK_KEY_TEXT_LINE_START);
    bn_key(NK_KEY_RIGHT);
    CHECK(model()->col == AED_C_TYPE);
    bn_type("A21N");
    bn_key(NK_KEY_ENTER);
    CHECK(model()->cur == 1);
    bn_key(NK_KEY_UP);
    rows_down(4);
    CHECK(model()->nmark == 5);
    n = aed_changes(model());
    bn_chord('D', GK_MOD_CMD);
    CHECK(aed_changes(model()) == n + 1); /* one step */
    for (i = 0; i < 10; i++)
        CHECK(strcmp(cell_of(i, AED_C_TYPE), i < 5 ? "A21N" : "A320") == 0);
    shot("25-2-filled");
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(strcmp(cell_of(3, AED_C_TYPE), "A320") == 0 && strcmp(cell_of(0, AED_C_TYPE), "A21N") == 0);
    bn_key(NK_KEY_TEXT_REDO);
    /* where they go: several at once with Ctrl+Enter */
    bn_key(NK_KEY_RIGHT);
    bn_key(NK_KEY_RIGHT);
    bn_key(NK_KEY_RIGHT);
    bn_key(NK_KEY_RIGHT);
    CHECK(model()->col == AED_C_ARR);
    CHECK(model()->nmark == 5 || model()->nmark == 0);
    if (model()->nmark == 0) {
        while (model()->cur > 0)
            bn_key(NK_KEY_UP);
        rows_down(4);
    }
    bn_type("EHAM");
    shot("25-3-several");
    bn_hold(NK_KEY_CTRL, 1);
    bn_key(NK_KEY_ENTER);
    bn_hold(NK_KEY_CTRL, 0);
    for (i = 0; i < 10; i++)
        CHECK(strcmp(cell_of(i, AED_C_ARR), i < 5 ? "EHAM" : "EGLL") == 0);
    /* sorted by the type, and back */
    CHECK(aed_document(model(), &was) == 0);
    CHECK(bn_click_on(T(gui_scenario_col_type)));
    CHECK(model()->sort == AED_C_TYPE && !model()->sort_down);
    CHECK(strcmp(cell_of(0, AED_C_TYPE), "A21N") == 0 && strcmp(cell_of(24, AED_C_TYPE), "B738") == 0);
    CHECK(aed_document(model(), &now) == 0);
    CHECK(same(&was, &now)); /* the file is as it was */
    sbx_air_free(&now);
    bn_wait(0.6);
    CHECK(bn_click_on(T(gui_scenario_col_type)));
    CHECK(strcmp(cell_of(0, AED_C_TYPE), "B738") == 0);
    shot("25-4-sorted");
    bn_wait(0.6);
    CHECK(bn_click_on(T(gui_scenario_table_more)));
    shot("25-5-more");
    bn_chord(GK_ESC, 0);
    CHECK(bn_click_on("#"));
    CHECK(model()->sort == -1);
    CHECK(aed_document(model(), &now) == 0);
    CHECK(same(&was, &now));
    sbx_air_free(&now);
    /* all of it away again, step by step, and back */
    n = 0;
    while (model()->npast > 0 && n++ < 200)
        bn_key(NK_KEY_TEXT_UNDO);
    CHECK(aed_count(model()) == 0);
    while (model()->nfuture > 0 && n++ < 400)
        bn_key(NK_KEY_TEXT_REDO);
    CHECK(aed_document(model(), &now) == 0);
    CHECK(same(&was, &now));
    sbx_air_free(&now);
    sbx_air_free(&was);
    bn_close();
}

/* What each entry of the menus does: the button "More", the right button on a cell and on the head of a column. */
static void menu(const char *entry)
{
    CHECK(bn_click_on(T(gui_scenario_table_more)));
    CHECK(bn_click_on(entry));
    bn_wait(0.6);
}

static void menus(void)
{
    static const char *const R1[] = {"EIN101", "A320", "104", NULL}, *const R2[] = {"EIN102", "B738", "105", NULL}, *const R3[] = {"EIN103", "A21N", "106", NULL};
    sbx_air d;
    begin_eizz(1360, 860, 1.0f);
    row(R1);
    row(R2);
    row(R3);
    click_cell(0, AED_C_CALLSIGN);
    menu(T(gui_scenario_table_move_down));
    CHECK(row_of("EIN101") == 1);
    menu(T(gui_scenario_table_move_up));
    CHECK(row_of("EIN101") == 0);
    menu(T(gui_scenario_table_duplicate_row));
    CHECK(aed_count(model()) == 4);
    menu(T(gui_scenario_table_delete_row));
    CHECK(aed_count(model()) == 3 && row_of("EIN101") == 0);
    click_cell(1, AED_C_CALLSIGN);
    menu(T(gui_scenario_table_copy));
    CHECK(strcmp(bn_clip(), "EIN102") == 0);
    menu(T(gui_scenario_table_new_below));
    CHECK(aed_count(model()) == 4 && aed_current(model()) != NULL && model()->cur == 2);
    bn_key(NK_KEY_TEXT_UNDO);
    click_cell(1, AED_C_TYPE);
    menu(T(gui_scenario_table_change));
    CHECK(tab()->k.ed == AF_CELL);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type("B77W");
    bn_key(NK_KEY_ENTER);
    CHECK(strcmp(cell_of(1, AED_C_TYPE), "B77W") == 0);
    /* the head of a column: sorted, and then the file as well */
    bn_move(tab()->cells.x + 40.0f + tab()->now[0] + 20.0f, tab()->cells.y - 12.0f);
    bn_press(NK_BUTTON_RIGHT, 1);
    bn_press(NK_BUTTON_RIGHT, 0);
    bn_frames(0);
    shot("menus-head");
    CHECK(bn_click_on(T(gui_scenario_table_sort_down)));
    bn_wait(0.6);
    CHECK(model()->sort == AED_C_TYPE && model()->sort_down && strcmp(cell_of(0, AED_C_TYPE), "B77W") == 0);
    bn_move(tab()->cells.x + 40.0f + tab()->now[0] + 20.0f, tab()->cells.y - 12.0f);
    bn_press(NK_BUTTON_RIGHT, 1);
    bn_press(NK_BUTTON_RIGHT, 0);
    bn_frames(0);
    CHECK(bn_click_on(T(gui_scenario_table_sort_keep)));
    bn_wait(0.6);
    CHECK(model()->sort == -1);
    CHECK(aed_document(model(), &d) == 0);
    CHECK(d.n == 3 && strcmp(d.e[0].ac.type, "B77W") == 0 && strcmp(d.e[1].ac.type, "A320") == 0 && strcmp(d.e[2].ac.type, "A21N") == 0);
    sbx_air_free(&d);
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(aed_document(model(), &d) == 0);
    CHECK(strcmp(d.e[0].ac.callsign, "EIN101") == 0);
    sbx_air_free(&d);
    /* columns that are not shown at first, and one that is hidden: the cursor goes over it */
    CHECK(tab()->now[AED_C_ENGINE] == 0.0f && tab()->now[AED_C_NOTE] == 0.0f);
    {
        float all = 0.0f;
        int c;
        for (c = 0; c < AED_COLS; c++)
            all += tab()->now[c];
        CHECK(fabsf(all + 40.0f - tab()->cells.w) < 1.0f); /* the last one has what is left */
    }
    bn_move(tab()->cells.x + 40.0f + tab()->now[0] + 20.0f, tab()->cells.y - 12.0f);
    bn_press(NK_BUTTON_RIGHT, 1);
    bn_press(NK_BUTTON_RIGHT, 0);
    bn_frames(0);
    CHECK(bn_click_on(T(gui_scenario_table_hide)));
    bn_wait(0.6);
    CHECK(tab()->now[AED_C_TYPE] == 0.0f);
    click_cell(0, AED_C_CALLSIGN);
    bn_key(NK_KEY_RIGHT);
    CHECK(model()->col == AED_C_PLACE);
    bn_key(NK_KEY_LEFT);
    CHECK(model()->col == AED_C_CALLSIGN);
    bn_move(tab()->cells.x + 60.0f, tab()->cells.y - 12.0f);
    bn_press(NK_BUTTON_RIGHT, 1);
    bn_press(NK_BUTTON_RIGHT, 0);
    bn_frames(0);
    CHECK(bn_click_on(TEXT(T(gui_scenario_table_show), T(gui_scenario_col_type))));
    bn_wait(0.6);
    CHECK(tab()->now[AED_C_TYPE] > 0.0f);
    bn_close();
}

/* Rows go to other programs and come from them, as .air lines. */
static void clipboard(void)
{
    static const char *const R1[] = {"EIN101", "A320", "104", "IFR", "", "EGLL", "FL240", "PESIT UN16", NULL},
                      *const R2[] = {"EIN102", "A320", "105", "IFR", "", "EGCC", "FL200", "DCT", NULL};
    char lines[2000];
    sbx_air a;
    sbx_format fmt = SBX_FMT_UNKNOWN;
    begin_eizz(1360, 860, 1.0f);
    row(R1);
    row(R2);
    click_cell(0, AED_C_CALLSIGN);
    rows_down(1);
    bn_key(NK_KEY_COPY);
    snprintf(lines, sizeof lines, "%s", bn_clip());
    CHECK(strncmp(lines, "EIN101:A320:J:I:EIZZ:EGLL:24000:PESIT UN16:", 43) == 0);
    CHECK(sbx_scenario_read(slice_make(lines, strlen(lines)), &a, NULL, &fmt) == 0 && fmt == SBX_FMT_AIR && sbx_air_count(&a) == 2);
    sbx_air_free(&a);
    CHECK(bn_sees(TEXT(TN(gui_scenario_say_copied, 2), 2)));
    /* pasted: numbers that are free, one step */
    bn_key(NK_KEY_PASTE);
    CHECK(aed_count(model()) == 4);
    CHECK(row_of("EIN103") < 4 && row_of("EIN104") < 4);
    shot("clip-pasted");
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(aed_count(model()) == 2);
    /* from another program: lines typed by hand */
    bn_clip_put("SAS7:A20N:J:I:EKCH:EIZZ:36000:DCT:/v/:2000:N:53.42500:-5.98000:2900:170:280\r\n");
    bn_key(NK_KEY_PASTE);
    CHECK(aed_count(model()) == 3 && row_of("SAS7") < 3);
    /* one word goes into the cell */
    click_cell(row_of("SAS7"), AED_C_TYPE);
    bn_clip_put("A333");
    bn_key(NK_KEY_PASTE);
    CHECK(strcmp(cell_of(row_of("SAS7"), AED_C_TYPE), "A333") == 0);
    /* and what cannot be in it is refused, in words */
    bn_clip_put("not a type at all");
    bn_key(NK_KEY_PASTE);
    CHECK(strcmp(cell_of(row_of("SAS7"), AED_C_TYPE), "A333") == 0);
    shot("clip-refused");
    {
        bn_text w;
        CHECK(bn_find(first(T(gui_scenario_why_type), 5), 0, 0, &w) && fabsf(w.r.y - tab()->cursor.y) < 60.0f); /* where it happened */
    }
    /* cut */
    click_cell(0, AED_C_CALLSIGN);
    bn_key(NK_KEY_CUT);
    CHECK(aed_count(model()) == 2 && strncmp(bn_clip(), "EIN101:", 7) == 0);
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(aed_count(model()) == 3 && strcmp(cell_of(0, AED_C_CALLSIGN), "EIN101") == 0);
    bn_close();
}

/* ---- what is in the file after each kind of change ------------------------------------------- */

/* A scenario with some of everything, one row a line, as said() has it. */
static const char KEEP[] =
    "{\"format\": \"openfsd scenario\", \"version\": 1, \"title\": \"Kept\", \"airport\": \"EIZZ\",\n"
    " \"briefing\": [\"First line\", \"Second line\"], \"x-made-by\": {\"tool\": 7},\n"
    " \"aircraft\": [\n"
    "  {\"notes\": \"Departures\"},\n"
    "  {\"callsign\": \"EIN101\", \"type\": \"A320\", \"at\": {\"stand\": \"101\"}, \"squawk\": \"2000\",\n"
    "   \"plan\": {\"rules\": \"IFR\", \"from\": \"EIZZ\", \"to\": \"EGLL\", \"altitude\": 24000, \"route\": \"PESIT UN16\", \"remarks\": \"/v/ first\"},\n"
    "   \"do\": [\"pushback\", \"taxi A 10L\"], \"notes\": \"slow crew\", \"x-colour\": \"red\"},\n"
    "  {\"callsign\": \"RYR202\", \"type\": \"B738\", \"at\": {\"stand\": \"102\"}, \"squawk\": \"4321\", \"after\": 60,\n"
    "   \"plan\": {\"rules\": \"IFR\", \"from\": \"EIZZ\", \"to\": \"LEMD\", \"altitude\": 36000, \"route\": \"DCT\"}},\n"
    "  {\"callsign\": \"BAW303\", \"type\": \"A319\", \"at\": {\"stand\": \"103\"}, \"squawk\": \"2000\", \"after\": 180,\n"
    "   \"plan\": {\"rules\": \"IFR\", \"from\": \"EIZZ\", \"to\": \"EGKK\", \"altitude\": 26000}},\n"
    "  {\"notes\": \"Arrivals\\nfrom the east\"},\n"
    "  {\"callsign\": \"DLH404\", \"type\": \"A321\", \"at\": {\"final\": \"28R\", \"distance\": 8}, \"squawk\": \"2000\",\n"
    "   \"plan\": {\"rules\": \"IFR\", \"from\": \"EDDF\", \"to\": \"EIZZ\", \"altitude\": 38000}, \"do\": [\"land 28R\"]},\n"
    "  {\"callsign\": \"EIABC\", \"type\": \"C172\", \"at\": {\"radial\": 340, \"distance\": 6.5, \"altitude\": 1500}, \"squawk\": \"7000\", \"after\": 300,\n"
    "   \"plan\": {\"rules\": \"VFR\", \"from\": \"EIWT\", \"to\": \"EIZZ\", \"altitude\": 1500}}\n"
    " ]}\n";
#define K_DEP "# Departures\n"
#define K_EIN "EIN101 A320 stand 101 I EIZZ-EGLL 24000 [PESIT UN16] [/v/ first] 2000 +0 do pushback; do taxi A 10L; note slow crew extra\n"
#define K_RYR "RYR202 B738 stand 102 I EIZZ-LEMD 36000 [DCT] [] 4321 +60\n"
#define K_BAW "BAW303 A319 stand 103 I EIZZ-EGKK 26000 [] [] 2000 +180\n"
#define K_ARR "# Arrivals|from the east\n"
#define K_DLH "DLH404 A321 final 28R 8.0 I EDDF-EIZZ 38000 [] [] 2000 +0 do land 28R;\n"
#define K_ABC "EIABC C172 radial 340 6.5 at 1500 V EIWT-EIZZ 1500 [] [] 7000 +300\n"
#define K_ALL K_DEP K_EIN K_RYR K_BAW K_ARR K_DLH K_ABC

static void bytes_of(const char *name, buf *b)
{
    char z[600];
    snprintf(z, sizeof z, "%s/%s", dir, name);
    buf_init(b, SBX_FILE_MAX);
    CHECK(gft_read(z, SBX_FILE_MAX, b) == 0);
}

/* The file, in words of this test: read again, and nothing of the editor's in it. */
static void said(const char *name, char *z, size_t cap)
{
    sbx_air a;
    size_t i, k, n = 0;
    z[0] = '\0';
    if (read_air(name, &a, NULL) != 0) {
        CHECK(0);
        return;
    }
    CHECK(strcmp(a.title, "Kept") == 0 && strcmp(a.airport, "EIZZ") == 0 && a.own_airport == NULL);
    CHECK(a.briefing != NULL && strcmp(a.briefing, "First line\nSecond line") == 0);
    CHECK(a.extra != NULL && strstr(a.extra, "x-made-by") != NULL);
#define SAY(...) (n += (size_t)snprintf(z + n, n < cap ? cap - n : 0, __VA_ARGS__), n = n < cap ? n : cap - 1u)
    for (i = 0; i < a.n; i++) {
        const sbx_acdef *d = &a.e[i].ac;
        if (!a.e[i].is_ac) {
            SAY("# ");
            for (k = 0; a.e[i].text[k] != '\0'; k++)
                SAY("%c", a.e[i].text[k] == '\n' ? '|' : a.e[i].text[k]);
            SAY("\n");
            continue;
        }
        SAY("%s %s ", d->callsign, d->type);
        switch (d->at) {
        case SBX_AT_PARKING: SAY("stand %s", d->at_name); break;
        case SBX_AT_FINAL: SAY("final %s %.1f", d->at_name, d->at_nm); break;
        case SBX_AT_RADIAL: SAY("radial %.0f %.1f", d->at_bearing, d->at_nm); break;
        default: SAY("free %.5f %.5f %.0f", d->pos.lat, d->pos.lon, d->heading); break;
        }
        if (d->at != SBX_AT_POSITION && d->have_alt)
            SAY(" at %.0f", d->alt_ft);
        SAY(" %c %s-%s %d [%s] [%s] %04d +%d", d->rules, d->dep, d->arr, d->cruise_ft, d->route, d->remarks, d->squawk, d->delay_s);
        for (k = 0; k < d->ncmd; k++)
            SAY(" do %s;", d->cmd[k]);
        if (d->note[0])
            SAY(" note %s", d->note);
        if (d->extra != NULL)
            SAY(" extra");
        SAY("\n");
    }
#undef SAY
    sbx_air_free(&a);
}

static int equal(const buf *a, const buf *b) { return a->len == b->len && memcmp(a->p, b->p, a->len) == 0; }

static void store(void)
{
    CHECK(aed_dirty(model()));
    bn_chord('S', GK_MOD_CMD);
    bn_wait(0.2);
    CHECK(!aed_dirty(model()));
}

/* What was just done is `steps` steps. Saved, it is `want`; undone and saved, the
 * file is what it was, byte for byte; done again, it is what it was before that. */
static void kept(const char *what, int steps, const char *want)
{
    static const char NAME[] = "kept.scenario.json";
    static char z[8000];
    static buf first; /* until the end of the program */
    buf did, back, again;
    int i, before = bn_fails;
    if (want == NULL) { /* the first time: only as it is written by us */
        buf_free(&first);
        bytes_of(NAME, &first);
        return;
    }
    store();
    bytes_of(NAME, &did);
    said(NAME, z, sizeof z);
    CHECK(strcmp(z, want) == 0);
    if (strcmp(z, want) != 0)
        fprintf(stderr, "%s: the file has\n%swhere it should have\n%s", what, z, want);
    for (i = 0; i < steps; i++)
        bn_key(NK_KEY_TEXT_UNDO);
    store();
    bytes_of(NAME, &back);
    CHECK(equal(&back, &first));
    for (i = 0; i < steps; i++)
        bn_key(NK_KEY_TEXT_REDO);
    store();
    bytes_of(NAME, &again);
    CHECK(equal(&again, &did));
    for (i = 0; i < steps; i++)
        bn_key(NK_KEY_TEXT_UNDO);
    store();
    if (bn_fails != before)
        fprintf(stderr, "that was: %s\n", what);
    buf_free(&did);
    buf_free(&back);
    buf_free(&again);
}

static void in_all(void) /* Ctrl+Enter */
{
    bn_hold(NK_KEY_CTRL, 1);
    bn_key(NK_KEY_ENTER);
    bn_hold(NK_KEY_CTRL, 0);
}

static void head_menu(aed_col c, const char *entry)
{
    float x = tab()->cells.x + 40.0f;
    int i;
    for (i = 0; i < (int)c; i++)
        x += tab()->now[i];
    bn_move(x + 20.0f, tab()->cells.y - 12.0f);
    bn_press(NK_BUTTON_RIGHT, 1);
    bn_press(NK_BUTTON_RIGHT, 0);
    bn_frames(0);
    CHECK(bn_click_on(entry));
    bn_wait(0.6);
}

/* A button of the panel at the right, not a cell that says the same. */
static void in_panel(const char *name)
{
    bn_text t;
    int i;
    for (i = 0; bn_find(name, 1, i, &t); i++)
        if (t.r.x > tab()->cells.x + tab()->cells.w && t.r.y > 120.0f) {
            bn_click(t.r.x + 4.0f, t.r.y + 4.0f);
            bn_wait(0.6);
            return;
        }
    CHECK(0);
}

static void the_file(void)
{
    char z[600];
    size_t r;
    buf b;
    buf_init(&b, SBX_FILE_MAX);
    CHECK(sbx_airport_write(desk_apt(1), &b) == 0);
    write_in("EIZZ.airport.json", b.p, b.len);
    buf_free(&b);
    write_in("kept.scenario.json", KEEP, sizeof KEEP - 1u);
    snprintf(z, sizeof z, "%s/kept.conf", dir);
    bn_open(1360, 860, 1.0f, z);
    snprintf(z, sizeof z, "%s/kept.scenario.json", dir);
    sbw_drop(bn_w, z);
    bn_wait(0.5);
    CHECK(aed_count(model()) == 5 && model()->apt != NULL && !aed_dirty(model()));
    /* written once by us, and nothing is lost by that */
    click_cell(row_of("RYR202"), AED_C_SQUAWK);
    bn_type("4322");
    bn_key(NK_KEY_ENTER);
    store();
    bn_key(NK_KEY_TEXT_UNDO);
    store();
    {
        char all[8000];
        said("kept.scenario.json", all, sizeof all);
        CHECK(strcmp(all, K_ALL) == 0);
        if (strcmp(all, K_ALL) != 0)
            fprintf(stderr, "%s", all);
    }
    kept("as it was", 0, NULL);

    /* a cell */
    click_cell(row_of("RYR202"), AED_C_TYPE);
    bn_type("B38M");
    bn_key(NK_KEY_ENTER);
    kept("a cell", 1, K_DEP K_EIN "RYR202 B38M stand 102 I EIZZ-LEMD 36000 [DCT] [] 4321 +60\n" K_BAW K_ARR K_DLH K_ABC);

    /* rows copied and pasted here: they lose nothing, the callsign and only that is another */
    click_cell(row_of("EIN101"), AED_C_CALLSIGN);
    rows_down(1);
    bn_key(NK_KEY_COPY);
    click_cell(row_of("DLH404"), AED_C_CALLSIGN);
    bn_key(NK_KEY_PASTE);
    kept("rows pasted", 1, K_DEP K_EIN K_RYR K_BAW K_ARR K_DLH
         "EIN102 A320 stand 101 I EIZZ-EGLL 24000 [PESIT UN16] [/v/ first] 2000 +0 do pushback; do taxi A 10L; note slow crew extra\n"
         "RYR203 B738 stand 102 I EIZZ-LEMD 36000 [DCT] [] 4321 +60\n" K_ABC);

    /* lines of another program, with a comment */
    bn_clip_put("; from elsewhere\r\nSAS7:A20N:J:I:EKCH:EIZZ:36000:DCT:/v/:2000:N:53.42500:-5.98000:2900:170:280\r\n");
    click_cell(row_of("EIABC"), AED_C_CALLSIGN);
    bn_key(NK_KEY_PASTE);
    kept("lines pasted", 1, K_ALL "# from elsewhere\nSAS7 A20N free 53.42500 -5.98000 280 I EKCH-EIZZ 36000 [DCT] [/v/] 2000 +0\n");

    /* one word into several cells */
    click_cell(row_of("EIN101"), AED_C_ARR);
    rows_down(2);
    click_cell(row_of("EIN101"), AED_C_ARR);
    rows_down(2);
    bn_clip_put("EHAM");
    bn_key(NK_KEY_PASTE);
    kept("a word pasted into several", 1, K_DEP "EIN101 A320 stand 101 I EIZZ-EHAM 24000 [PESIT UN16] [/v/ first] 2000 +0 do pushback; do taxi A 10L; note slow crew extra\n"
         "RYR202 B738 stand 102 I EIZZ-EHAM 36000 [DCT] [] 4321 +60\n"
         "BAW303 A319 stand 103 I EIZZ-EHAM 26000 [] [] 2000 +180\n" K_ARR K_DLH K_ABC);

    /* cut, with the heading between them, and pasted at the end: two steps */
    click_cell(row_of("BAW303"), AED_C_CALLSIGN);
    rows_down(2);
    bn_key(NK_KEY_CUT);
    CHECK(aed_count(model()) == 3);
    click_cell(row_of("EIABC"), AED_C_CALLSIGN);
    bn_key(NK_KEY_PASTE);
    kept("cut and pasted", 2, K_DEP K_EIN K_RYR K_ABC K_BAW K_ARR K_DLH);

    /* filled down: the type */
    click_cell(row_of("EIN101"), AED_C_TYPE);
    rows_down(2);
    bn_chord('D', GK_MOD_CMD);
    kept("types filled down", 1, K_DEP K_EIN "RYR202 A320 stand 102 I EIZZ-LEMD 36000 [DCT] [] 4321 +60\n"
         "BAW303 A320 stand 103 I EIZZ-EGKK 26000 [] [] 2000 +180\n" K_ARR K_DLH K_ABC);
    /* over a heading: it stays what it is. Times go on in the step of the first two */
    click_cell(row_of("EIN101"), AED_C_AFTER);
    rows_down(5);
    CHECK(bn_click_on(T(gui_scenario_table_fill)));
    bn_wait(0.6);
    kept("times filled down", 1, K_DEP K_EIN K_RYR "BAW303 A319 stand 103 I EIZZ-EGKK 26000 [] [] 2000 +120\n" K_ARR
         "DLH404 A321 final 28R 8.0 I EDDF-EIZZ 38000 [] [] 2000 +180 do land 28R;\n"
         "EIABC C172 radial 340 6.5 at 1500 V EIWT-EIZZ 1500 [] [] 7000 +240\n");
    /* stands: each the next free one */
    click_cell(row_of("RYR202"), AED_C_PLACE);
    bn_type("201");
    bn_key(NK_KEY_ENTER);
    bn_key(NK_KEY_UP);
    rows_down(1);
    bn_chord('D', GK_MOD_CMD);
    kept("stands filled down", 2, K_DEP K_EIN "RYR202 B738 stand 201 I EIZZ-LEMD 36000 [DCT] [] 4321 +60\n"
         "BAW303 A319 stand 202 I EIZZ-EGKK 26000 [] [] 2000 +180\n" K_ARR K_DLH K_ABC);

    /* sorted: the file does not change, and what is changed then goes where it belongs */
    head_menu(AED_C_CALLSIGN, T(gui_scenario_table_sort_up));
    CHECK(!aed_dirty(model()) && strcmp(cell_of(0, AED_C_CALLSIGN), "BAW303") == 0);
    click_cell(0, AED_C_CRUISE);
    bn_type("FL280");
    bn_key(NK_KEY_ENTER);
    kept("changed while sorted", 1, K_DEP K_EIN K_RYR "BAW303 A319 stand 103 I EIZZ-EGKK 28000 [] [] 2000 +180\n" K_ARR K_DLH K_ABC);
    CHECK(model()->sort == AED_C_CALLSIGN); /* undo and saving leave the view alone */
    /* several beside each other in the view, apart in the file */
    r = row_of("EIABC");
    click_cell(r, AED_C_SQUAWK);
    rows_down(1);
    CHECK(aed_marked(model(), row_of("EIABC")) && aed_marked(model(), row_of("EIN101")));
    bn_type("5501");
    in_all();
    kept("several while sorted", 1, K_DEP "EIN101 A320 stand 101 I EIZZ-EGLL 24000 [PESIT UN16] [/v/ first] 5501 +0 do pushback; do taxi A 10L; note slow crew extra\n"
         K_RYR K_BAW K_ARR K_DLH "EIABC C172 radial 340 6.5 at 1500 V EIWT-EIZZ 1500 [] [] 5501 +300\n");
    /* the order is given to the file: headings first, as it is said there */
    head_menu(AED_C_CALLSIGN, T(gui_scenario_table_sort_keep));
    kept("the order of the view", 1, K_DEP K_ARR K_BAW K_DLH K_ABC K_EIN K_RYR);
    CHECK(model()->sort == -1);

    /* several at once: typed and Ctrl+Enter, the panel, and what may be empty is emptied */
    click_cell(row_of("EIN101"), AED_C_ROUTE);
    rows_down(2);
    bn_type("dct pesit");
    in_all();
    kept("routes of several", 1, K_DEP "EIN101 A320 stand 101 I EIZZ-EGLL 24000 [DCT PESIT] [/v/ first] 2000 +0 do pushback; do taxi A 10L; note slow crew extra\n"
         "RYR202 B738 stand 102 I EIZZ-LEMD 36000 [DCT PESIT] [] 4321 +60\n"
         "BAW303 A319 stand 103 I EIZZ-EGKK 26000 [DCT PESIT] [] 2000 +180\n" K_ARR K_DLH K_ABC);
    click_cell(row_of("EIN101"), AED_C_CALLSIGN);
    rows_down(1);
    in_panel("VFR");
    kept("rules of several", 1, K_DEP "EIN101 A320 stand 101 V EIZZ-EGLL 24000 [PESIT UN16] [/v/ first] 2000 +0 do pushback; do taxi A 10L; note slow crew extra\n"
         "RYR202 B738 stand 102 V EIZZ-LEMD 36000 [DCT] [] 4321 +60\n" K_BAW K_ARR K_DLH K_ABC);
    click_cell(row_of("EIN101"), AED_C_ROUTE);
    rows_down(1);
    menu(T(gui_scenario_table_empty_many));
    kept("routes emptied", 1, K_DEP "EIN101 A320 stand 101 I EIZZ-EGLL 24000 [] [/v/ first] 2000 +0 do pushback; do taxi A 10L; note slow crew extra\n"
         "RYR202 B738 stand 102 I EIZZ-LEMD 36000 [] [] 4321 +60\n" K_BAW K_ARR K_DLH K_ABC);

    /* rows: away, moved, doubled; a heading is another text */
    click_cell(row_of("RYR202"), AED_C_CALLSIGN);
    rows_down(1);
    CHECK(bn_click_on(T(gui_scenario_table_delete)));
    bn_wait(0.6);
    kept("two deleted", 1, K_DEP K_EIN K_ARR K_DLH K_ABC);
    click_cell(row_of("BAW303"), AED_C_CALLSIGN);
    menu(T(gui_scenario_table_move_down));
    kept("moved below the heading", 1, K_DEP K_EIN K_RYR K_ARR K_BAW K_DLH K_ABC);
    click_cell(row_of("DLH404"), AED_C_CALLSIGN);
    CHECK(bn_click_on(T(gui_scenario_table_duplicate)));
    bn_wait(0.6);
    kept("doubled", 1, K_DEP K_EIN K_RYR K_BAW K_ARR K_DLH "DLH405 A321 final 28R 13.0 I EDDF-EIZZ 38000 [] [] 2000 +0 do land 28R;\n" K_ABC);
    click_cell(0, AED_C_CALLSIGN);
    bn_type("Out");
    bn_key(NK_KEY_ENTER);
    kept("a heading", 1, "# Out\n" K_EIN K_RYR K_BAW K_ARR K_DLH K_ABC);
    bn_close();
}

/* Aircraft on the map: where they are on the screen. */
static void where(const char *callsign, float *x, float *y)
{
    const sbc *c = sbx_air_map(tab());
    const sbx_acdef *d = aed_aircraft(model(), row_of(callsign));
    double px = 0.0, py = 0.0;
    CHECK(d != NULL);
    if (d != NULL)
        sbv_screen(sbc_view(c), sbc_xy(c, d->pos), &px, &py);
    *x = (float)px;
    *y = (float)py;
}

static void drag(float x0, float y0, float x1, float y1, const char *half)
{
    int i;
    bn_move(x0, y0);
    bn_press(NK_BUTTON_LEFT, 1);
    bn_frames(2);
    for (i = 1; i <= 8; i++) {
        bn_move(x0 + (x1 - x0) * (float)i / 8.0f, y0 + (y1 - y0) * (float)i / 8.0f);
        bn_frames(1);
    }
    if (half != NULL)
        shot(half);
    bn_press(NK_BUTTON_LEFT, 0);
    bn_frames(0);
    bn_wait(0.6);
}

static void on_the_map(void)
{
    static const char *const R1[] = {"EIN101", "A320", "104", NULL}, *const R2[] = {"EIN102", "A320", "105", NULL};
    float x, y, x1, y1;
    sbv_view v;
    sbx_pt p;
    double before;
    int n;
    begin_eizz(1360, 860, 1.0f);
    row(R1);
    row(R2);
    /* a stand that is taken: it is said while dragging */
    where("EIN101", &x, &y);
    where("EIN102", &x1, &y1);
    v = *sbc_view(sbx_air_map(tab()));
    n = aed_changes(model());
    drag(x, y, x1, y1, "map-1-taken");
    CHECK(memcmp(&v, sbc_view(sbx_air_map(tab())), sizeof v) == 0); /* the map stays */
    CHECK(aed_changes(model()) <= n + 1);
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(strcmp(cell_of(row_of("EIN101"), AED_C_PLACE), "104") == 0);
    /* to a final: near the line of 28R */
    where("EIN101", &x, &y);
    at(9000.0, 2650.0, &x1, &y1);
    drag(x, y, x1, y1, "map-2-final");
    CHECK(strncmp(cell_of(row_of("EIN101"), AED_C_PLACE), "final ", 6) == 0);
    CHECK(memcmp(&v, sbc_view(sbx_air_map(tab())), sizeof v) == 0);
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(strcmp(cell_of(row_of("EIN101"), AED_C_PLACE), "104") == 0);
    /* Esc in the middle: nothing has happened */
    n = aed_changes(model());
    where("EIN101", &x, &y);
    bn_move(x, y);
    bn_press(NK_BUTTON_LEFT, 1);
    bn_frames(2);
    bn_move(x + 90.0f, y + 40.0f);
    bn_frames(2);
    bn_chord(GK_ESC, 0);
    bn_press(NK_BUTTON_LEFT, 0);
    bn_frames(0);
    CHECK(strcmp(cell_of(row_of("EIN101"), AED_C_PLACE), "104") == 0 && aed_changes(model()) == n);
    /* somewhere else, and there turned with the handle; on a stand it has none */
    bn_wait(0.6);
    where("EIN101", &x, &y);
    at(1200, 600, &x1, &y1);
    drag(x, y, x1, y1, NULL);
    CHECK(aed_current(model())->at == SBX_AT_POSITION && strcmp(aed_current(model())->callsign, "EIN101") == 0);
    n = aed_changes(model());
    where("EIN101", &x, &y);
    CHECK(aed_handle(model(), 11.0 / sbc_view(sbx_air_map(tab()))->ppf, &p) == 1);
    {
        double px, py;
        sbv_screen(sbc_view(sbx_air_map(tab())), sbc_xy(sbx_air_map(tab()), p), &px, &py);
        x1 = (float)px;
        y1 = (float)py;
    }
    before = aed_current(model())->heading;
    drag(x1, y1, x + 40.0f, y - 40.0f, "map-3-turned");
    CHECK(fabs(aed_current(model())->heading - before) > 1.0);
    CHECK(aed_changes(model()) == n + 1);
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(fabs(aed_current(model())->heading - before) < 0.01);
    /* a new one where it is clicked twice */
    at(-2050, -1200 + 220 * 6, &x, &y);
    bn_click(x, y);
    bn_click(x, y);
    bn_wait(0.6);
    CHECK(aed_count(model()) == 3);
    CHECK(aed_current(model()) != NULL && aed_current(model())->at == SBX_AT_PARKING);
    shot("map-4-new");
    /* the menu there */
    at(1200, 0, &x, &y);
    bn_move(x, y);
    bn_press(NK_BUTTON_RIGHT, 1);
    bn_press(NK_BUTTON_RIGHT, 0);
    bn_frames(0);
    shot("map-5-menu");
    CHECK(bn_click_on(T(gui_scenario_map_new_here)));
    CHECK(aed_count(model()) == 4 && aed_current(model())->at == SBX_AT_POSITION);
    bn_close();
}

/* When they join, on the time line. */
static void time_line(void)
{
    static const char *const R1[] = {"EIN101", "A320", "104", NULL}, *const R2[] = {"EIN102", "A320", "105", NULL},
                      *const R3[] = {"EIN103", "A320", "106", NULL};
    bn_text a;
    int t0, i;
    begin_eizz(1360, 860, 1.0f);
    row(R1);
    row(R2);
    row(R3);
    CHECK(bn_click_on(T(gui_scenario_table_time_line)));
    bn_wait(0.6);
    /* out of "At the start" to about ten minutes */
    for (i = 0; bn_find("EIN102", 1, i, &a) && a.r.y < 560.0f; i++)
        ;
    drag(a.r.x + 5.0f, a.r.y + 5.0f, 450.0f, 640.0f, "time-1");
    t0 = aed_aircraft(model(), row_of("EIN102"))->delay_s;
    CHECK(t0 > 300 && t0 < 900 && t0 % 30 == 0);
    CHECK(aed_aircraft(model(), row_of("EIN101"))->delay_s == 0);
    bn_key(NK_KEY_RIGHT); /* half a minute later */
    CHECK(aed_aircraft(model(), row_of("EIN102"))->delay_s == t0 + 30);
    bn_key(NK_KEY_LEFT);
    CHECK(aed_aircraft(model(), row_of("EIN102"))->delay_s == t0);
    /* several: the second and the third follow each other */
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_wait(0.3);
    shot("time-2-all");
    bn_key(NK_KEY_RIGHT);
    CHECK(aed_aircraft(model(), row_of("EIN101"))->delay_s == 30);
    CHECK(aed_aircraft(model(), row_of("EIN102"))->delay_s == t0 + 30);
    CHECK(aed_aircraft(model(), row_of("EIN103"))->delay_s == 30);
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(aed_aircraft(model(), row_of("EIN103"))->delay_s == 0);
    /* in the table it is a cell */
    CHECK(bn_click_on(T(gui_scenario_table_table)));
    bn_wait(0.6);
    CHECK(strcmp(cell_of(0, AED_C_AFTER), "") == 0);
    bn_close();
}

/* What cannot be done says why, on hover and in the status line when it is clicked all the same. */
static void grey(void)
{
    bn_text b;
    begin_eizz(1360, 860, 1.0f);
    CHECK(bn_click_on(T(gui_scenario_load)));
    CHECK(bn_sees("This window was opened without a network."));
    shot("grey-click");
    CHECK(bn_find(T(gui_scenario_table_fill), 1, 0, &b));
    bn_move(b.r.x + 5.0f, b.r.y + 5.0f);
    bn_wait(1.5);
    CHECK(bn_sees(first(T(gui_scenario_table_fill_none), 4)));
    shot("grey-hover");
    bn_close();
    bn_open(1360, 860, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_reset(); /* it is on, but there is no session */
    bn_wait(0.3);
    sbw_go(bn_w, SBW_SCENARIO);
    bn_frames(3);
    CHECK(bn_click_on(T(gui_scenario_begin_new_button)));
    bn_wait(0.6);
    {
        int n = desk_sent();
        CHECK(bn_click_on(T(gui_scenario_load)));
        bn_wait(0.3);
        CHECK(bn_sees("Join a session first, in the tab Control."));
        CHECK(desk_sent() == n);
    }
    bn_close();
}

/* A tab of the panel at the right. */
static void panel(const char *name)
{
    bn_text t;
    int i;
    for (i = 0; bn_find(name, 1, i, &t); i++)
        if (t.r.y > 78.0f && t.r.y < 116.0f) {
            bn_click(t.r.x + 4.0f, t.r.y + 4.0f);
            return;
        }
    CHECK(0);
}

/* The field after a label in the panel at the right. */
static void fill(const char *label, const char *text)
{
    bn_text t;
    int i;
    for (i = 0; bn_find(label, 1, i, &t); i++)
        if (t.r.x > tab()->cells.x + tab()->cells.w) {
            bn_click(t.r.x + 100.0f, t.r.y + 8.0f);
            bn_key(NK_KEY_TEXT_SELECT_ALL);
            if (text[0])
                bn_type(text);
            else
                bn_key(NK_KEY_DEL);
            return;
        }
    fprintf(stderr, "no field \"%s\"\n", label);
    CHECK(0);
}

/* A click into the field after a label in the panel at the right. */
static void in_field(const char *label)
{
    bn_text t;
    int i;
    for (i = 0; bn_find(label, 1, i, &t); i++)
        if (t.r.x > tab()->cells.x + tab()->cells.w) {
            bn_click(t.r.x + 100.0f, t.r.y + 8.0f);
            bn_wait(0.6);
            return;
        }
    CHECK(0);
}

/* A file with something that cannot be read, or that is changed in reading, says so when it opens. */
static void what_is_told(void)
{
    static const char ONE_LINE[] = "EIN 12:A320:J:I:EIZZ:EGLL:24000:DCT:/v/:2000:N:53.41672:-6.27984:240:0:273\n",
                      THREE[] = "nonsense\nEIN12:A320:J:I:EIZZ:EGLL:24000:DCT:/v/:2000:N:53.41672:-6.27984:240:0:273\nmore of it\n";
    char z[600], what[300], line[400];
    bn_open(1360, 860, 1.0f, "");
    write_in("odd.air", ONE_LINE, sizeof ONE_LINE - 1u);
    snprintf(z, sizeof z, "%s/odd.air", dir);
    sbw_drop(bn_w, z);
    bn_wait(0.5);
    CHECK(aed_count(model()) == 1);
    text_snprintf(what, sizeof what, T(sweatbox_air_read_callsign_blank), "EIN12");
    text_snprintf(line, sizeof line, T(gui_edit_lost_at_line), 1, what);
    CHECK(bn_sees(TEXT(T(gui_edit_open_changed), "odd.air", line)));
    write_in("odd2.air", THREE, sizeof THREE - 1u);
    snprintf(z, sizeof z, "%s/odd2.air", dir);
    sbw_drop(bn_w, z);
    bn_wait(0.5);
    CHECK(aed_count(model()) == 1);
    text_snprintf(what, sizeof what, T(sweatbox_air_read_bad_fields), "nonsense");
    text_snprintf(line, sizeof line, T(gui_edit_lost_at_line), 1, what);
    CHECK(bn_sees(TEXT(TN(gui_edit_open_not_read_more, 1), "odd2.air", line, 1)));
    shot("told");
    bn_close();
}

/* A long list of suggestions that was scrolled, then a short one: it begins at its top. */
static void short_list(void)
{
    int i;
    begin_eizz(1360, 860, 1.0f);
    sbw_open_text(bn_w, SBW_SCENARIO, "Kept", slice_make(KEEP, sizeof KEEP - 1u));
    bn_wait(0.5);
    click_cell(row_of("EIN101"), AED_C_PLACE);
    bn_type("1");
    bn_frames(2);
    CHECK(bn_sees(T(gui_scenario_suggest_final)) || bn_sees(T(gui_scenario_suggest_free)));
    for (i = 0; i < 11; i++)
        bn_key(NK_KEY_DOWN);
    CHECK(tab()->k.sg_top > 1);
    bn_chord(GK_ESC, 0);
    bn_chord(GK_ESC, 0);
    click_cell(row_of("RYR202"), AED_C_PLACE);
    bn_type("r"); /* in the first frame already */
    CHECK(tab()->k.nsg == 1 && tab()->k.sg_top == 0);
    CHECK(bn_sees(T(gui_scenario_suggest_radial)));
    bn_chord(GK_ESC, 0);
    bn_close();
}

/* The keyboard goes where the last click was. */
static void the_keyboard(void)
{
    const char *const LABEL[] = {T(gui_scenario_one_callsign), T(gui_scenario_one_type), T(gui_scenario_one_cruise), T(gui_scenario_one_remarks)};
    size_t i, arr;
    begin_eizz(1360, 860, 1.0f);
    sbw_open_text(bn_w, SBW_SCENARIO, "Kept", slice_make(KEEP, sizeof KEEP - 1u));
    bn_wait(0.5);
    for (i = 0; i < 4; i++) { /* a field of the panel, and back to the row it is about */
        click_cell(row_of("RYR202"), AED_C_CALLSIGN);
        in_field(LABEL[i]);
        CHECK(tab()->k.ed != 0);
        click_cell(row_of("RYR202"), AED_C_CALLSIGN);
        CHECK(tab()->k.ed == 0);
        bn_key(NK_KEY_TEXT_SELECT_ALL);
        CHECK(model()->nmark == model()->nview);
        click_cell(row_of("RYR202"), AED_C_CALLSIGN);
    }
    /* a heading of two lines: what is typed on its row is not lost, and Esc brings the old one back */
    for (arr = 0; aed_row(model(), arr)->is_ac || strstr(aed_row(model(), arr)->text, "east") == NULL; arr++)
        ;
    click_cell(arr, AED_C_CALLSIGN);
    bn_type("I");
    bn_type("n");
    CHECK(tab()->k.ed == AF_HEADING_TEXT && strcmp(tab()->k.text, "In") == 0);
    shot("heading-typed");
    click_cell(arr, AED_C_CALLSIGN);
    CHECK(tab()->k.ed == 0 && strcmp(aed_row(model(), arr)->text, "In") == 0);
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(strcmp(aed_row(model(), arr)->text, "Arrivals\nfrom the east") == 0 && !aed_dirty(model()));
    bn_type("x");
    bn_chord(GK_ESC, 0);
    CHECK(tab()->k.ed == 0 && !aed_dirty(model()));
    bn_key(NK_KEY_ENTER);
    bn_wait(0.1);
    CHECK(tab()->k.ed == AF_HEADING_TEXT);
    click_cell(arr, AED_C_CALLSIGN);
    CHECK(tab()->k.ed == 0);
    bn_key(NK_KEY_DOWN);
    CHECK(model()->cur == arr + 1u);
    bn_close();
}

static const char *const ONE[] = {"EIN101", "A320", "104", "IFR", "", "EGLL", "FL240", "PESIT UN16", NULL};

/* The choice "Route" in the panel: beside "Radial", because the flight plan has a label of the same name. */
static int on_route(void)
{
    bn_text radial, x;
    int i;
    if (!bn_find(T(gui_scenario_place_radial), 1, 0, &radial))
        return 0;
    for (i = 0; bn_find(T(gui_scenario_place_route), 1, i, &x); i++)
        if (fabsf(x.r.y - radial.r.y) < 3.0f && x.r.x > radial.r.x) {
            bn_click(x.r.x + 3.0f, x.r.y + 3.0f);
            return 1;
        }
    return 0;
}

/* The panel of one aircraft: every field, headings, the first commands. */
static void details(void)
{
    const sbx_acdef *d;
    size_t n;
    begin_eizz(1360, 860, 1.0f);
    row(ONE);
    bn_key(NK_KEY_UP);
    fill(T(gui_scenario_one_callsign), "EIN7KP");
    bn_key(NK_KEY_TAB);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type("b738");
    bn_key(NK_KEY_ENTER);
    d = aed_current(model());
    CHECK(strcmp(d->callsign, "EIN7KP") == 0 && strcmp(d->type, "B738") == 0);
    CHECK(bn_click_on(T(gui_scenario_place_final)));
    bn_wait(0.3);
    d = aed_current(model());
    CHECK(d->at == SBX_AT_FINAL);
    shot("one-to-final");
    fill(T(gui_scenario_place_height), "3000");
    bn_key(NK_KEY_ENTER);
    fill(T(gui_scenario_place_speed), "180");
    bn_key(NK_KEY_ENTER);
    d = aed_current(model());
    CHECK(d->have_alt && d->alt_ft == 3000.0 && d->have_speed && d->speed_kt == 180.0);
    CHECK(bn_click_on(T(gui_scenario_place_radial)));
    bn_wait(0.3);
    CHECK(aed_current(model())->at == SBX_AT_RADIAL);
    shot("one-radial");
    CHECK(on_route());
    bn_wait(0.3);
    d = aed_current(model());
    CHECK(d->at == SBX_AT_FIX && fabs(d->at_nm - 60.0) < 0.01 && strcmp(d->at_name, "EGLL") == 0 && !d->have_alt);
    fill(T(gui_scenario_place_begins), "pesit-20");
    bn_key(NK_KEY_ENTER);
    fill(T(gui_scenario_place_height), "fl200");
    bn_key(NK_KEY_ENTER);
    d = aed_current(model());
    CHECK(d->at == SBX_AT_FIX && fabs(d->at_nm - 20.0) < 0.01 && strcmp(d->at_name, "PESIT") == 0 && d->have_alt && fabs(d->alt_ft - 20000.0) < 1.0);
    CHECK(bn_sees(T(gui_scenario_place_of_route)) && bn_sees(T(gui_scenario_place_knots_route)));
    shot("one-route");
    fill(T(gui_scenario_place_begins), "40%");
    bn_key(NK_KEY_ENTER);
    CHECK(aed_current(model())->at == SBX_AT_ROUTE && fabs(aed_current(model())->at_nm - 40.0) < 0.01 && aed_current(model())->have_alt);
    CHECK(bn_click_on(T(gui_scenario_place_free)));
    bn_wait(0.3);
    CHECK(aed_current(model())->at == SBX_AT_POSITION);
    shot("one-free");
    CHECK(bn_click_on(T(gui_scenario_place_stand)));
    bn_wait(0.3);
    CHECK(aed_current(model())->at == SBX_AT_PARKING);
    /* what is typed stays when the focus goes elsewhere */
    fill(T(gui_scenario_one_remarks), "/v/ student one");
    CHECK(bn_click_on(T(gui_scenario_table_table)));
    CHECK(strcmp(aed_current(model())->remarks, "/v/ student one") == 0);
    fill(T(gui_scenario_one_after), "2:30");
    bn_key(NK_KEY_ENTER);
    CHECK(aed_current(model())->delay_s == 150);
    /* a stand from the list, which says who is on them */
    bn_wait(0.5);
    {
        bn_text t;
        CHECK(bn_find(T(gui_scenario_place_next), 1, 0, &t));
        bn_click(t.r.x - 40.0f, t.r.y + 6.0f);
        bn_wait(0.2);
        shot("one-stands");
        bn_chord(GK_ESC, 0);
    }
    /* the first commands, completed from the table */
    bn_move((float)1360 - 100.0f, 700.0f);
    bn_wheel(-20.0f);
    bn_frames(3);
    CHECK(bn_click_on("taxi A B 27"));
    bn_type("tax");
    bn_wait(0.3);
    shot("one-command");
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type("taxi A 28R");
    bn_key(NK_KEY_ENTER);
    bn_wait(0.2);
    CHECK(aed_current(model())->ncmd == 1 && strcmp(aed_current(model())->cmd[0], "taxi A 28R") == 0);
    CHECK(strcmp(cell_of(0, AED_C_DO), "taxi A 28R") == 0);
    shot("one-command-2");
    /* a heading above it */
    n = model()->nview;
    CHECK(bn_click_on(T(gui_scenario_table_more)));
    CHECK(bn_click_on(T(gui_scenario_table_heading_below)));
    bn_wait(0.2);
    CHECK(model()->nview == n + 1u);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type("First wave");
    bn_click(400.0f, 780.0f);
    CHECK(aed_row(model(), 1) != NULL && !aed_row(model(), 1)->is_ac && strcmp(aed_row(model(), 1)->text, "First wave") == 0);
    shot("one-heading");
    bn_close();
}

/* What is wrong is said at the cell, in the panel and in the list, and mended from each. */
static void trouble(void)
{
    static const char *const TWO[] = {"EIN102", "A320", "104", "IFR", "", "EGCC", NULL};
    size_t i;
    begin_eizz(1360, 860, 1.0f);
    row(ONE);
    row(TWO);
    bn_wait(1.0);
    CHECK(model()->issues.n > 0);
    CHECK(aed_on_stand(model(), "104", 0) == 1);
    shot("trouble-1");
    panel(T(gui_scenario_tab_problems));
    bn_wait(0.3);
    shot("trouble-2-list");
    for (i = 0; i < model()->issues.n && model()->issues.v[i].code != SBX_I_SAME_SPOT; i++)
        ;
    CHECK(i < model()->issues.n);
    if (i < model()->issues.n) {
        char label[AED_LABEL];
        CHECK(aed_fix_label(model(), &model()->issues.v[i], label, sizeof label) == 1);
        CHECK(bn_click_on(label));
        bn_wait(1.0);
        CHECK(strcmp(cell_of(0, AED_C_PLACE), cell_of(1, AED_C_PLACE)) != 0);
        for (i = 0; i < model()->issues.n && model()->issues.v[i].code != SBX_I_SAME_SPOT; i++)
            ;
        CHECK(i == model()->issues.n);
        bn_key(NK_KEY_TEXT_UNDO);
        bn_wait(1.0);
    }
    /* by the menu of the cell */
    for (i = 0; i < 2 && model()->issues.n > 0; i++)
        if (model()->issues.v[0].surface == (int)model()->view[i])
            break;
    click_cell(i, AED_C_PLACE);
    {
        float x = tab()->cursor.x + 20.0f, y = tab()->cursor.y + 10.0f;
        bn_move(x, y);
        bn_press(NK_BUTTON_RIGHT, 1);
        bn_press(NK_BUTTON_RIGHT, 0);
        bn_frames(0);
    }
    shot("trouble-3-menu");
    CHECK(bn_sees(T(gui_scenario_table_fixes)));
    bn_chord(GK_ESC, 0);
    bn_close();
}

/* Closing or opening with unsaved work asks; what was not saved comes back after a crash. */
static void unsaved(void)
{
    char z[600], path[600];
    sbx_air was, now;
    snprintf(z, sizeof z, "%s/crash.conf", dir);
    bn_open(1000, 700, 1.0f, z);
    sbw_go(bn_w, SBW_SCENARIO);
    bn_frames(3);
    CHECK(bn_click_on(T(gui_scenario_begin_new_button)));
    bn_wait(0.2);
    row(ONE);
    CHECK(aed_dirty(model()));
    snprintf(path, sizeof path, "%s/evening.air", dir);
    sbw_drop(bn_w, path);
    bn_wait(0.5);
    CHECK(bn_sees("Cancel") && aed_count(model()) == 1);
    shot("unsaved-open");
    bn_chord(GK_ESC, 0);
    CHECK(!bn_sees("Cancel") && aed_count(model()) == 1);
    sbw_close(bn_w);
    bn_frames(3);
    CHECK(sbw_closed(bn_w) == 0);
    shot("unsaved-close");
    bn_chord(GK_ESC, 0);
    bn_frames(3);
    CHECK(sbw_closed(bn_w) == 0);
    bn_type("EIN555"); /* and this is only being typed */
    CHECK(aed_document(model(), &was) == 0);
    bn_wait(8.0);
    bn_close(); /* the power goes */
    bn_open(1000, 700, 1.0f, z);
    sbw_go(bn_w, SBW_SCENARIO);
    bn_frames(5);
    shot("unsaved-back");
    CHECK(bn_click_on(T(gui_edit_left_back)));
    bn_wait(0.3);
    CHECK(aed_dirty(model()));
    CHECK(aed_count(model()) == 2 && row_of("EIN555") == 1); /* also what was only being typed */
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(aed_document(model(), &now) == 0);
    CHECK(same(&was, &now));
    sbx_air_free(&was);
    sbx_air_free(&now);
    bn_close();
}

/* From the library, back to it, into the session, and the session's aircraft as a scenario. */
static void library(void)
{
    sbx_air a, d;
    buf b;
    size_t n;
    const char *z;
    int i;
    bn_open(1360, 860, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(3);
    sbx_air_init(&a);
    {
        sbx_acdef x;
        char why[200];
        sbx_acdef_init(&x);
        gw_copy(x.callsign, sizeof x.callsign, "EIN9");
        gw_copy(x.type, sizeof x.type, "A320");
        x.engine = 'J';
        CHECK(sbx_place_parking(&x, desk_apt(1), "102", text_lang_now, why, sizeof why) == 0);
        CHECK(sbx_air_insert(&a, 0, &x) == 0);
        sbx_acdef_free(&x);
    }
    gw_copy(a.airport, sizeof a.airport, "EIZZ");
    buf_init(&b, SBX_FILE_MAX);
    CHECK(sbx_scenario_write(&a, &b) == 0);
    desk_shelve(V2_SBX_F_SCENARIO, "morning", b.p, b.len);
    buf_free(&b);
    bn_frames(3);
    sbw_go(bn_w, SBW_SCENARIO);
    bn_frames(3);
    shot("library-begin");
    CHECK(bn_click_on(T(gui_scenario_begin_library)));
    bn_wait(0.2);
    shot("library-menu");
    CHECK(bn_click_on("morning"));
    bn_wait(0.5);
    CHECK(aed_count(model()) == 1 && !aed_dirty(model()));
    CHECK(model()->apt != NULL && tab()->src == AIR_FROM_SESSION); /* the session is at that airport */
    CHECK(aed_document(model(), &d) == 0);
    CHECK(same(&a, &d));
    sbx_air_free(&a);
    sbx_air_free(&d);
    /* another callsign, still being typed: Ctrl+S takes it along */
    click_cell(0, AED_C_CALLSIGN);
    bn_type("EIN10");
    bn_chord('S', GK_MOD_CMD);
    bn_wait(0.5);
    CHECK(strcmp(desk_last(), "(put) scenario morning") == 0 && !aed_dirty(model()));
    z = desk_shelf(V2_SBX_F_SCENARIO, "morning", &n);
    CHECK(z != NULL && sbx_scenario_read(slice_make(z, n), &a, NULL, NULL) == 0 && strcmp(a.e[0].ac.callsign, "EIN10") == 0);
    sbx_air_free(&a);
    /* refused: still unsaved, and why */
    click_cell(0, AED_C_CALLSIGN);
    bn_type("EIN11");
    bn_key(NK_KEY_ENTER);
    desk_refuse("(put)", "The library is full.");
    CHECK(bn_click_on("Save"));
    bn_wait(0.5);
    CHECK(aed_dirty(model()) && bn_sees("The library is full."));
    desk_refuse("", "");
    /* into the session in one step: uploaded, loaded, and there */
    CHECK(bn_click_on(T(gui_scenario_load)));
    bn_wait(0.5);
    CHECK(strcmp(desk_line(-2), "(put) scenario morning") == 0 && strcmp(desk_last(), "scenario morning") == 0);
    CHECK(sbw_tab_shown(bn_w) == SBW_CONTROL);
    /* the same while another tab is in front: it goes on, and the user stays where they are */
    sbw_go(bn_w, SBW_SCENARIO);
    bn_wait(0.3);
    click_cell(0, AED_C_CALLSIGN);
    bn_type("EIN12");
    bn_key(NK_KEY_ENTER);
    n = (size_t)desk_sent();
    desk_hold = 1;
    CHECK(bn_click_on(T(gui_scenario_load)));
    bn_wait(0.2);
    shot("library-loading");
    { /* the tab: a button on the map is called the same */
        bn_text t;
        CHECK(bn_find(T(gui_sweatbox_tab_airport), 1, 0, &t));
        bn_click(t.r.x + t.r.w / 2.0f, t.r.y + t.r.h / 2.0f);
    }
    CHECK(sbw_tab_shown(bn_w) == SBW_AIRPORT);
    desk_hold = 0;
    bn_wait(0.5);
    CHECK(sbw_tab_shown(bn_w) == SBW_AIRPORT);
    CHECK((size_t)desk_sent() == n + 2u && strcmp(desk_last(), "scenario morning") == 0);
    z = desk_shelf(V2_SBX_F_SCENARIO, "morning", &n);
    CHECK(z != NULL && sbx_scenario_read(slice_make(z, n), &a, NULL, NULL) == 0 && strcmp(a.e[0].ac.callsign, "EIN12") == 0);
    sbx_air_free(&a);
    bn_close();

    /* what flies there now */
    bn_open(1360, 860, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(6);
    bn_frames(3);
    sbw_go(bn_w, SBW_SCENARIO);
    bn_frames(3);
    CHECK(bn_click_on(T(gui_scenario_file_take)));
    bn_wait(0.5);
    CHECK(aed_count(model()) == (size_t)desk_nac && aed_dirty(model()));
    for (i = 0; i < desk_nac; i++)
        CHECK(row_of(desk_ac[i].callsign) < model()->nview);
    others_text = 1; /* routes as people file them */
    shot("library-taken");
    others_text = 0;
    /* there is work now: taking them once more asks */
    panel(T(gui_scenario_tab_scenario));
    bn_move(1260.0f, 700.0f);
    bn_wheel(-30.0f);
    bn_frames(3);
    CHECK(bn_click_on(T(gui_scenario_file_take)));
    bn_wait(0.3);
    CHECK(bn_sees("Cancel"));
    bn_chord(GK_ESC, 0);
    bn_close();
}

/* Has the server's file a flight with this callsign first? */
static int on_server(const char *file, const char *callsign)
{
    sbx_air a;
    size_t n = 0;
    const char *z = desk_shelf(V2_SBX_F_SCENARIO, file, &n);
    int rc;
    if (z == NULL || sbx_scenario_read(slice_make(z, n), &a, NULL, NULL) != 0)
        return 0;
    rc = a.n > 0 && a.e[0].is_ac && strcmp(a.e[0].ac.callsign, callsign) == 0;
    sbx_air_free(&a);
    return rc;
}

static void rename_first(const char *callsign)
{
    click_cell(0, AED_C_CALLSIGN);
    bn_type(callsign);
    bn_key(NK_KEY_ENTER);
}

/* Connected, Save puts everything on the server, also what is new or came from this computer. A file is written by "Save as a
 * file", and by Save when there is no server. */
static void where_save_goes(void)
{
    static const char *const ROW[] = {"EIN101", "A320", "104", "IFR", "", "EGLL", NULL};
    char z[600];
    buf was, b;
    sbx_air a;
    int sent, i;
    /* a new one */
    begin_eizz(1360, 860, 1.0f);
    bn_net(SBW_ONLINE, NULL);
    desk_scene(3);
    bn_frames(3);
    row(ROW);
    bn_wait(0.3);
    CHECK(aed_document(model(), &a) == 0);
    buf_init(&b, SBX_FILE_MAX);
    CHECK(sbx_scenario_write(&a, &b) == 0);
    sbx_air_free(&a);
    write_in("mine.scenario.json", b.p, b.len); /* and the same as a file, for later */
    buf_free(&b);
    bytes_of("mine.scenario.json", &was);
    sent = desk_sent();
    CHECK(bn_click_on(T(gui_edit_bar_save)));
    bn_wait(0.5);
    CHECK(!sbw_modal(bn_w) && desk_sent() == sent + 1 && strncmp(desk_last(), "(put) scenario ", 15) == 0);
    CHECK(on_server(desk_last() + 15, "EIN101") && !aed_dirty(model()));
    /* one of this computer, twice: also the second time without a question, and its file stays as it was */
    snprintf(z, sizeof z, "%s/mine.scenario.json", dir);
    sbw_drop(bn_w, z);
    bn_wait(0.5);
    CHECK(bn_sees("mine.scenario.json") && !aed_dirty(model()));
    for (i = 0; i < 2; i++) {
        rename_first(i ? "EIN3" : "EIN2");
        sent = desk_sent();
        bn_chord('S', GK_MOD_CMD);
        bn_wait(0.5);
        CHECK(!sbw_modal(bn_w) && desk_sent() == sent + 1 && strcmp(desk_last(), "(put) scenario mine") == 0);
        CHECK(on_server("mine", i ? "EIN3" : "EIN2") && !aed_dirty(model()));
        bytes_of("mine.scenario.json", &b);
        CHECK(equal(&b, &was));
        buf_free(&b);
    }
    /* as a file: nothing is sent */
    rename_first("EIN4");
    sent = desk_sent();
    bn_chord('S', GK_MOD_CMD | GK_MOD_SHIFT);
    bn_frames(3);
    CHECK(sbw_modal(bn_w) && bn_sees(T(gui_edit_save_title_scenario)));
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    snprintf(z, sizeof z, "%s/beside", dir);
    bn_type(z);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.5);
    CHECK(read_air("beside.scenario.json", &a, NULL) == 0 && strcmp(a.e[0].ac.callsign, "EIN4") == 0);
    sbx_air_free(&a);
    CHECK(desk_sent() == sent && on_server("mine", "EIN3"));
    bytes_of("mine.scenario.json", &b);
    CHECK(equal(&b, &was));
    buf_free(&b);
    buf_free(&was);
    bn_close();
    /* without a server it goes into the file that it is from */
    bn_open(1360, 860, 1.0f, "");
    snprintf(z, sizeof z, "%s/mine.scenario.json", dir);
    sbw_drop(bn_w, z);
    bn_wait(0.5);
    rename_first("EIN5");
    CHECK(bn_click_on(T(gui_edit_bar_save)));
    bn_wait(0.5);
    CHECK(!sbw_modal(bn_w) && !aed_dirty(model()));
    CHECK(read_air("mine.scenario.json", &a, NULL) == 0 && strcmp(a.e[0].ac.callsign, "EIN5") == 0);
    sbx_air_free(&a);
    bn_close();
}

/* EIZZ under another code, as a file. */
static void as_code(const char *icao, const char *file, int shelf)
{
    sbx_apt a;
    buf b;
    CHECK(sbx_apt_copy(&a, desk_apt(1)) == 0);
    gw_copy(a.icao, sizeof a.icao, icao);
    buf_init(&b, SBX_FILE_MAX);
    CHECK(sbx_airport_write(&a, &b) == 0);
    if (file != NULL)
        write_in(file, (const char *)b.p, b.len);
    if (shelf) {
        int i;
        desk_shelve(V2_SBX_F_AIRPORT, icao, (const char *)b.p, b.len);
        for (i = 0; i < desk_files; i++)
            if (strcmp(desk_file[i].name, icao) == 0)
                gw_copy(desk_file[i].icao, sizeof desk_file[i].icao, icao);
    }
    if (file == NULL && !shelf)
        sbw_open_text(bn_w, SBW_AIRPORT, icao, buf_slice(&b));
    buf_free(&b);
    sbx_apt_free(&a);
}

static void other(const char *entry)
{
    panel(T(gui_scenario_tab_scenario));
    bn_frames(3);
    CHECK(bn_click_on(T(gui_scenario_file_other)));
    bn_wait(0.2);
    if (entry != NULL)
        CHECK(bn_click_on(entry));
    bn_wait(0.5);
}

static int at_airport(const char *icao, int src)
{
    int ok = model()->apt != NULL && strcmp(model()->apt->icao, icao) == 0 && tab()->src == src && strcmp(model()->head.airport, icao) == 0;
    if (!ok)
        fprintf(stderr, "at %s (%s) from %d, not at %s from %d\n", model()->apt != NULL ? model()->apt->icao : "none", model()->head.airport, tab()->src, icao, src);
    return ok;
}

/* The airport of a scenario from each place that can have it, and kept in the file: the session gets both in one. */
static void sources(void)
{
    static const char *const R1[] = {"EIN101", "A320", "104", NULL};
    sbx_air d;
    char z[600];
    size_t n;
    const char *q;
    as_code("EIAA", "EIAA.airport.json", 0);
    begin_eizz(1360, 860, 1.0f);
    row(R1);
    CHECK(at_airport("EIZZ", AIR_FROM_EDITOR));
    other(NULL);
    CHECK(bn_sees(T(gui_scenario_source_session_none))); /* there is no session */
    shot("sources-alone");
    bn_chord(GK_ESC, 0);
    bn_wait(0.2);
    other(T(gui_scenario_source_session)); /* grey: nothing happens */
    CHECK(at_airport("EIZZ", AIR_FROM_EDITOR));
    bn_chord(GK_ESC, 0);
    bn_wait(0.2);
    other(T(gui_scenario_source_file));
    snprintf(z, sizeof z, "%s/EIAA.airport.json", dir);
    bn_type(z);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.5);
    CHECK(at_airport("EIAA", AIR_FROM_FILE) && bn_sees("EIAA.airport.json"));
    shot("sources-file");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(3);
    as_code("EIBB", NULL, 1);
    bn_wait(0.3);
    CHECK(at_airport("EIAA", AIR_FROM_FILE)); /* what comes later does not take its place */
    other(T(gui_scenario_source_session));
    CHECK(at_airport("EIZZ", AIR_FROM_SESSION));
    other("EIBB");
    CHECK(at_airport("EIBB", AIR_FROM_SERVER) && bn_sees(TEXT(T(gui_scenario_file_source_server), "EIBB")));
    other(NULL);
    shot("sources-server");
    CHECK(bn_click_on(T(gui_scenario_source_editor)));
    bn_wait(0.3);
    CHECK(at_airport("EIZZ", AIR_FROM_EDITOR));
    /* a step like any other */
    CHECK(bn_click_on("Undo"));
    bn_wait(0.5);
    CHECK(strcmp(model()->head.airport, "EIBB") == 0 && at_airport("EIBB", AIR_FROM_SERVER)); /* looked for where it can be had */
    CHECK(bn_click_on("Redo"));
    bn_wait(0.5);
    CHECK(at_airport("EIZZ", AIR_FROM_EDITOR));
    /* one that is no airport */
    desk_shelve(V2_SBX_F_AIRPORT, "EICC", "nothing of the kind", 19);
    bn_wait(0.3);
    other("EICC");
    CHECK(at_airport("EIZZ", AIR_FROM_EDITOR) && bn_sees(T(gui_scenario_say_airport_unreadable)));
    /* the stand is the same one at all of them */
    CHECK(strcmp(cell_of(0, AED_C_PLACE), "104") == 0 && model()->issues.errors == 0);
    other("EIBB");
    CHECK(bn_click_on(T(gui_scenario_file_embed)));
    bn_wait(0.3);
    CHECK(model()->head.embed);
    CHECK(bn_click_on(T(gui_scenario_load)));
    bn_wait(0.5);
    q = desk_shelf(V2_SBX_F_SCENARIO, desk_last() + 9, &n);
    CHECK(q != NULL && sbx_scenario_read(slice_make(q, n), &d, NULL, NULL) == 0);
    if (q != NULL) {
        CHECK(d.own_airport != NULL && strcmp(d.own_airport->icao, "EIBB") == 0 && d.own_airport->ns == desk_apt(1)->ns && strcmp(d.airport, "EIBB") == 0);
        write_in("alone.scenario.json", q, n);
        sbx_air_free(&d);
    }
    bn_close();
    /* and it works alone, where nobody has that airport */
    bn_open(1360, 860, 1.0f, "");
    snprintf(z, sizeof z, "%s/alone.scenario.json", dir);
    sbw_open(bn_w, z);
    bn_wait(0.5);
    CHECK(at_airport("EIBB", AIR_OWN) && model()->head.embed && !aed_dirty(model()) && strcmp(cell_of(0, AED_C_PLACE), "104") == 0);
    panel(T(gui_scenario_tab_scenario));
    bn_wait(0.3);
    CHECK(bn_sees(T(gui_scenario_file_source_file)));
    bn_close();
}

/* The tag at the edge of the map about those further out, whatever it says how many there are. */
static int further_out(bn_text *t)
{
    int n;
    for (n = 1; n <= 100; n++)
        if (bn_find(TEXT(TN(gui_scenario_map_beyond, n), n), 1, 0, t))
            return 1;
    return 0;
}

/* The one about the aircraft chosen, whatever it says how far away it is. */
static int far_away(bn_text *t)
{
    int n;
    char nm[16];
    for (n = 0; n <= 300; n++) {
        snprintf(nm, sizeof nm, "%d", n);
        if (bn_find(TEXT(T(gui_scenario_map_away), aed_current(model())->callsign, nm), 1, 0, t))
            return 1;
    }
    return 0;
}

static void look(void)
{
    int i;
    begin_eizz(1360, 860, 1.0f);
    CHECK(bn_click_on(T(gui_scenario_add_many)));
    bn_wait(0.3);
    shot("many-1");
    CHECK(bn_click_on(T(gui_scenario_many_add)));
    bn_wait(0.5);
    CHECK(bn_click_on(T(gui_scenario_many_arrivals)));
    bn_wait(0.3);
    shot("many-2");
    { /* they are further out than what is seen: one click there, and back when they are added and the panel is left */
        sbv_view v = *sbc_view(sbx_air_map(tab()));
        bn_text far;
        CHECK(further_out(&far));
        bn_click(far.r.x + 5.0f, far.r.y + 5.0f);
        bn_wait(0.6);
        CHECK(!further_out(&far));
        CHECK(sbc_view(sbx_air_map(tab()))->ppf < v.ppf);
        shot("many-2-far");
        panel(T(gui_scenario_tab_aircraft));
        bn_wait(0.6);
        CHECK(fabs(sbc_view(sbx_air_map(tab()))->ppf / v.ppf - 1.0) < 1e-6 && fabs(sbc_view(sbx_air_map(tab()))->cx - v.cx) < 5.0);
        panel(T(gui_scenario_add_many));
        bn_wait(0.6);
    }
    CHECK(bn_click_on(T(gui_scenario_many_add)));
    bn_wait(0.5);
    CHECK(bn_click_on(T(gui_scenario_many_circuits)));
    bn_wait(0.3);
    shot("many-3");
    CHECK(bn_click_on(T(gui_scenario_many_add)));
    bn_wait(0.5);
    panel(T(gui_scenario_tab_aircraft));
    bn_wait(0.5);
    shot("one-many");
    bn_key(NK_KEY_UP);
    bn_key(NK_KEY_UP);
    bn_wait(0.5);
    shot("one-final");
    CHECK(bn_click_on(T(gui_scenario_map_field)));
    bn_wait(0.5);
    shot("one-beyond");
    { /* the arrow at the edge leads to it */
        bn_text far;
        double px, py;
        const struct nk_rect m = tab()->map;
        CHECK(far_away(&far));
        bn_click(far.r.x + 5.0f, far.r.y + 5.0f);
        bn_wait(0.6);
        CHECK(!far_away(&far));
        sbv_screen(sbc_view(sbx_air_map(tab())), sbc_xy(sbx_air_map(tab()), aed_current(model())->pos), &px, &py);
        CHECK(px > m.x && px < m.x + m.w && py > m.y && py < m.y + m.h);
        CHECK(bn_click_on(T(gui_scenario_map_field)));
        bn_wait(0.6);
    }
    for (i = 0; i < 9; i++)
        bn_key(NK_KEY_UP);
    bn_wait(0.5);
    shot("one-stand");
    bn_key(NK_KEY_DOWN);
    bn_hold(NK_KEY_SHIFT, 1);
    bn_key(NK_KEY_DOWN);
    bn_key(NK_KEY_DOWN);
    bn_hold(NK_KEY_SHIFT, 0);
    bn_wait(0.5);
    shot("one-several");
    {
        size_t i2, ac = 0;
        for (i2 = 0; i2 < model()->nview; i2++)
            ac += aed_marked(model(), i2) && aed_aircraft(model(), i2) != NULL;
        CHECK(model()->nmark == 3 && ac == 2); /* a heading is among them, and is not counted */
        CHECK(bn_count(TEXT(TN(gui_scenario_table_chosen, ac), (int)ac)) == 1);
        CHECK(!bn_sees(TEXT(TN(gui_scenario_table_chosen, 3), 3)));
        CHECK(bn_count(TEXT(TN(gui_scenario_one_chosen, ac), (int)ac)) == 1);
    }
    CHECK(bn_click_on(T(gui_scenario_table_time_line)));
    bn_wait(0.5);
    shot("times");
    panel(T(gui_scenario_tab_scenario));
    bn_wait(0.5);
    shot("file");
    CHECK(bn_click_on(T(gui_scenario_tab_problems)));
    bn_wait(0.5);
    shot("problems");
    bn_close();
}

/* Every panel, list and menu at every size there may be: nothing is cut. */
static void sizes(void)
{
    static const struct {
        int w, h;
        float scale;
        const char *name;
    } SIZES[] = {{1360, 860, 1.0f, "1360"}, {1000, 700, 1.0f, "1000"}, {1000, 700, 2.0f, "1000x2"}, {900, 560, 1.0f, "900"},
                 {900, 560, 1.25f, "900x1.25"}, {900, 560, 1.5f, "900x1.5"}, {900, 560, 1.75f, "900x1.75"}, {1099, 600, 1.0f, "1099"},
                 {2400, 1300, 1.0f, "2400"}};
    static const char *const PANEL[] = {"Aircraft", "Add many", "Scenario", "Problems"}; /* the names of the pictures */
    static const char *const MANY[] = {"Departures", "Arrivals", "Circuits"};
    static const char *const PLACE[] = {"Stand", "Final", "Radial", "Route", "Free"};
    const char *const panel_name[] = {T(gui_scenario_tab_aircraft), T(gui_scenario_add_many), T(gui_scenario_tab_scenario), T(gui_scenario_tab_problems)};
    const char *const many_name[] = {T(gui_scenario_many_departures), T(gui_scenario_many_arrivals), T(gui_scenario_many_circuits)};
    const char *const place_name[] = {T(gui_scenario_place_stand), T(gui_scenario_place_final), T(gui_scenario_place_radial), T(gui_scenario_place_route), T(gui_scenario_place_free)};
    size_t i, k;
    int down;
    char z[80];
    for (i = 0; i < sizeof SIZES / sizeof SIZES[0]; i++) {
#define PICTURE(...) (snprintf(z, sizeof z, __VA_ARGS__), shot(z))
#define ALL_DOWN() \
    for (bn_move((float)SIZES[i].w - 60.0f, (float)SIZES[i].h - 90.0f), down = 0; down < 8; down++) \
    bn_wheel(-4.0f), bn_frames(2), CHECK(bn_cut_text() == 0 && dots() == 0)
        bn_open(SIZES[i].w, SIZES[i].h, SIZES[i].scale, "");
        sbw_go(bn_w, SBW_SCENARIO);
        bn_frames(3);
        PICTURE("%s-0-begin", SIZES[i].name);
        {
            buf b;
            buf_init(&b, SBX_FILE_MAX);
            CHECK(sbx_airport_write(desk_apt(1), &b) == 0);
            sbw_open_text(bn_w, SBW_AIRPORT, "EIZZ", buf_slice(&b));
            buf_free(&b);
        }
        bn_wait(0.3);
        sbw_go(bn_w, SBW_SCENARIO);
        sbw_open_text(bn_w, SBW_SCENARIO, "Kept", slice_make(KEEP, sizeof KEEP - 1u));
        bn_wait(0.5);
        CHECK(aed_count(model()) == 5 && model()->apt != NULL);
        for (k = 0; k < 4; k++) {
            size_t j;
            panel(panel_name[k]);
            bn_wait(0.6);
            PICTURE("%s-1-%s", SIZES[i].name, PANEL[k]);
            ALL_DOWN();
            for (j = 0; k == 1 && j < 3; j++) {
                in_panel(many_name[j]);
                PICTURE("%s-2-%s", SIZES[i].name, MANY[j]);
                ALL_DOWN();
                bn_wheel(99.0f);
                bn_frames(2);
            }
        }
        panel(T(gui_scenario_tab_aircraft));
        bn_wait(0.6);
        /* one of each place, and several */
        for (k = 0; k < 5; k++) {
            static const char *const WHO[] = {"EIN101", "DLH404", "EIABC", "EIN101", "BAW303"};
            click_cell(row_of(WHO[k]), AED_C_CALLSIGN);
            if (k == 3) {
                CHECK(on_route());
                bn_wait(0.6);
            } else
                in_panel(place_name[k]);
            PICTURE("%s-3-%s", SIZES[i].name, PLACE[k]);
            ALL_DOWN();
            bn_wheel(99.0f);
            bn_frames(2);
        }
        click_cell(row_of("EIN101"), AED_C_CALLSIGN);
        in_panel(place_name[0]);
        rows_down(2);
        PICTURE("%s-3-several", SIZES[i].name);
        ALL_DOWN();
        bn_wheel(99.0f);
        /* the menus */
        CHECK(bn_click_on(T(gui_scenario_table_more)));
        bn_frames(2);
        PICTURE("%s-4-more", SIZES[i].name);
        bn_chord(GK_ESC, 0);
        bn_wait(0.6);
        CHECK(bn_click_on("File"));
        bn_frames(2);
        PICTURE("%s-4-file", SIZES[i].name);
        bn_chord(GK_ESC, 0);
        bn_wait(0.6);
        CHECK(bn_click_on(T(gui_scenario_map_show)));
        bn_frames(2);
        PICTURE("%s-4-show", SIZES[i].name);
        bn_chord(GK_ESC, 0);
        bn_wait(0.6);
        bn_move(tab()->cells.x + 60.0f, tab()->cells.y - 12.0f);
        bn_press(NK_BUTTON_RIGHT, 1);
        bn_press(NK_BUTTON_RIGHT, 0);
        bn_frames(2);
        PICTURE("%s-4-head", SIZES[i].name);
        bn_chord(GK_ESC, 0);
        bn_wait(0.6);
        CHECK(bn_click_on(T(gui_scenario_table_time_line)));
        bn_wait(0.6);
        PICTURE("%s-5-times", SIZES[i].name);
        bn_close();
#undef PICTURE
#undef ALL_DOWN
    }
}

/* ---- files of others, only on this machine: OPENFSD_SWEATBOX_CORPUS ------------------------------ */

static slice trimmed(slice s)
{
    while (s.n > 0 && ((unsigned char)s.p[0] <= ' '))
        s = slice_make(s.p + 1, s.n - 1u);
    while (s.n > 0 && ((unsigned char)s.p[s.n - 1u] <= ' '))
        s.n--;
    return s;
}

/* The fields of the nth line with an aircraft, or the nth with a comment that says something. */
static size_t line_of(const buf *b, int comment, size_t nth, slice out[20])
{
    size_t i = 0;
    while (i < b->len) {
        size_t from = i, n;
        slice l;
        while (i < b->len && b->p[i] != '\n')
            i++;
        l = trimmed(slice_make((const char *)b->p + from, i - from));
        i++;
        if (l.n == 0 || (l.p[0] == ';') != comment)
            continue;
        if (comment) {
            while (l.n > 0 && l.p[0] == ';')
                l = trimmed(slice_make(l.p + 1, l.n - 1u));
            if (l.n == 0)
                continue;
        }
        if (nth-- > 0)
            continue;
        for (n = 0, from = 0; n < 20u; n++) {
            size_t to = from;
            while (to < l.n && (comment || l.p[to] != ':'))
                to++;
            out[n] = trimmed(slice_make(l.p + from, to - from));
            if (to >= l.n)
                return n + 1u;
            from = to + 1u;
        }
        return n;
    }
    return 0;
}

static int same_field(slice a, slice b)
{
    double x, y;
    size_t i;
    for (i = 0; a.n == b.n && i < a.n && toupper((unsigned char)a.p[i]) == toupper((unsigned char)b.p[i]); i++)
        ;
    if (a.n == b.n && i == a.n)
        return 1;
    return slice_to_double(a, &x) == 0 && slice_to_double(b, &y) == 0 && fabs(x - y) < 0.000006;
}

/* Two .air files say the same: read here, without the reader they are made with. */
static int same_air(const char *name, const buf *a, const buf *b, int unblanked)
{
    slice x[20], y[20];
    size_t i, k, n, m, bad = 0, lines = 0;
    int comment;
    for (comment = 0; comment < 2; comment++)
        for (i = 0;; i++) {
            n = line_of(a, comment, i, x);
            m = line_of(b, comment, i, y);
            if (n == 0 && m == 0)
                break;
            lines++;
            if (n != m && bad++ < 5u)
                fprintf(stderr, "%s: %s %u has %u fields, then %u\n", name, comment ? "comment" : "aircraft", (unsigned)i + 1u, (unsigned)n, (unsigned)m);
            for (k = 0; k < n && k < m; k++)
                if (!same_field(x[k], y[k]) && !(k == 0 && !comment && unblanked && x[k].n == y[k].n + 1u && memchr(x[k].p, ' ', x[k].n) != NULL) && !(k == 15u && !comment && slice_eq_cstr(x[k], "0") && slice_eq_cstr(y[k], "360")) &&
                    !(k == 6u && !comment && slice_eq_cstr(x[k], "NONE")) && bad++ < 5u)
                    fprintf(stderr, "%s: %s %u, field %u: \"%.*s\" is \"%.*s\"\n", name, comment ? "comment" : "aircraft", (unsigned)i + 1u,
                            (unsigned)k + 1u, (int)x[k].n, x[k].p, (int)y[k].n, y[k].p);
        }
    printf("%s: %u lines compared, %u differences\n", name, (unsigned)lines, (unsigned)bad);
    return bad == 0;
}

static void corpus_airports(void *ud, const char *name, int is_dir, uint64_t size, int64_t mtime)
{
    char z[900];
    buf b;
    (void)size, (void)mtime;
    snprintf(z, sizeof z, "%s/%s", (const char *)ud, name);
    if (is_dir) {
        if (name[0] != '.')
            (void)plat_list(z, corpus_airports, z);
        return;
    }
    if (!fl_ext(name, ".apt"))
        return;
    buf_init(&b, SBX_FILE_MAX);
    CHECK(gft_read(z, SBX_FILE_MAX, &b) == 0);
    write_in(name, b.p, b.len);
    buf_free(&b);
}

/* A copy of it is opened, saved, exported, opened again, and all of it is changed and undone. */
static void corpus_file(void *ud, const char *name, int is_dir, uint64_t size, int64_t mtime)
{
    static int number;
    char z[900], own[40], out[60], old[60];
    buf b, e;
    sbx_air a, d;
    sbx_format fmt = SBX_FMT_UNKNOWN;
    size_t n, i;
    int k, told;
    (void)mtime;
    snprintf(z, sizeof z, "%s/%s", (const char *)ud, name);
    if (is_dir) {
        if (name[0] != '.')
            (void)plat_list(z, corpus_file, z);
        return;
    }
    if (!fl_ext(name, ".air"))
        return;
    number++;
    snprintf(own, sizeof own, "corpus%d.air", number);
    snprintf(out, sizeof out, "corpus%d.scenario.json", number);
    snprintf(old, sizeof old, "corpus%d-out.air", number);
    buf_init(&b, SBX_FILE_MAX);
    CHECK(gft_read(z, SBX_FILE_MAX, &b) == 0);
    write_in(own, b.p, b.len);
    bn_open(1360, 860, 1.0f, "");
    bn_frames(2);
    snprintf(z, sizeof z, "%s/%s", dir, own);
    sbw_drop(bn_w, z);
    bn_wait(0.6);
    if (size == 0) { /* nothing in it: that is said */
        CHECK(bn_sees("is neither an airport nor a scenario"));
        bn_close();
        buf_free(&b);
        return;
    }
    CHECK(sbw_tab_shown(bn_w) == SBW_SCENARIO);
    told = bn_sees(", without the blank."); /* a blank in a callsign goes, and that is said */
    n = aed_count(model());
    CHECK(n > 0 && !aed_dirty(model()));
    printf("%s: %u aircraft, %u problems, airport %s\n", name, (unsigned)n, (unsigned)model()->issues.n, model()->apt != NULL ? model()->apt->icao : "none");
    snprintf(z, sizeof z, "corpus-%d", number);
    shot(z);
    panel(T(gui_scenario_tab_problems));
    bn_wait(0.6);
    snprintf(z, sizeof z, "corpus-%d-problems", number);
    shot(z);
    panel(T(gui_scenario_tab_aircraft));
    bn_wait(0.6);
    /* saved in our own format */
    bn_chord('S', GK_MOD_CMD);
    bn_wait(0.3);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    snprintf(z, sizeof z, "%s/%s", dir, out);
    bn_type(z);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.4);
    CHECK(read_air(out, &a, &fmt) == 0 && fmt == SBX_FMT_SCENARIO && sbx_air_count(&a) == n);
    buf_init(&e, SBX_FILE_MAX);
    CHECK(sbx_air_write(&a, &e, NULL) == 0);
    CHECK(same_air(name, &b, &e, told));
    buf_free(&e);
    /* and exported */
    CHECK(bn_click_on("File"));
    CHECK(bn_click_on(T(gui_edit_menu_export)));
    bn_wait(0.4);
    if (bn_says(T(gui_edit_export_text)))
        CHECK(bn_click_on(T(gui_edit_export_yes)));
    bn_wait(0.4);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    snprintf(z, sizeof z, "%s/%s", dir, old);
    bn_type(z);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.4);
    bytes_of(old, &e);
    CHECK(same_air(name, &b, &e, told));
    buf_free(&e);
    /* everything is done to all of it, and undone */
    CHECK(aed_document(model(), &d) == 0);
    click_cell(0, AED_C_TYPE);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type("A320");
    in_all();
    click_cell(0, AED_C_CALLSIGN);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    menu(T(gui_scenario_table_duplicate_row));
    CHECK(aed_count(model()) == 2u * n);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    if (bn_sees(T(gui_scenario_map_name_stands)))
        CHECK(bn_click_on(T(gui_scenario_map_name_stands)));
    bn_wait(0.6);
    menu(T(gui_scenario_table_delete_row));
    for (k = 0; k < 50 && model()->npast > 0; k++)
        bn_key(NK_KEY_TEXT_UNDO);
    CHECK(aed_document(model(), &a) == 0);
    CHECK(same(&a, &d) && !aed_dirty(model()));
    for (i = 0; i < 50 && model()->nfuture > 0; i++)
        bn_key(NK_KEY_TEXT_REDO);
    CHECK(aed_count(model()) == 0);
    sbx_air_free(&a);
    sbx_air_free(&d);
    buf_free(&b);
    bn_close();
}

void scenario_tab(const char *to)
{
    const char *tmp = getenv("TMPDIR");
    shots = to;
    snprintf(dir, sizeof dir, "%s/sbxui-air-%ld", tmp != NULL && tmp[0] ? tmp : "/tmp", (long)getpid());
    (void)plat_remove_tree(dir);
    CHECK(plat_mkdir(dir) == 0);
    CHECK(setenv("HOME", dir, 1) == 0); /* nothing of these tests goes to the user's own */
    by_keyboard();
    open_change_save();
    twenty_five();
    menus();
    clipboard();
    the_file();
    on_the_map();
    time_line();
    what_is_told();
    short_list();
    the_keyboard();
    details();
    trouble();
    unsaved();
    library();
    where_save_goes();
    sources();
    grey();
    look();
    sizes();
    if (getenv("OPENFSD_SWEATBOX_CORPUS") != NULL) {
        char z[900];
        snprintf(z, sizeof z, "%s", getenv("OPENFSD_SWEATBOX_CORPUS"));
        others_text = 1;
        (void)plat_list(z, corpus_airports, z);
        (void)plat_list(z, corpus_file, z);
        others_text = 0;
    }
    (void)plat_remove_tree(dir);
}

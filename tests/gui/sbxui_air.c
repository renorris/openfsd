/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The scenario editor's screen, used like a person does (bench.h). */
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

static const char *shots;
static char dir[400];
static int others_text; /* names in it are not the test's: they may be too long */

static void shot(const char *name)
{
    char z[600];
    CHECK(bn_cut_text() == 0);
    CHECK(sbx_air_kit(sbw_tab_state(bn_w, SBW_SCENARIO))->unsaid == 0); /* every grey button says why */
    if (!others_text)
        CHECK(bn_dots() == 0);
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%s/air-%s.png", shots, name);
    (void)bn_shot(z);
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
    CHECK(bn_click_on("Begin"));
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
    CHECK(strcmp(cell_of(1, AED_C_PLACE), "final 28R 8 nm") == 0);
    CHECK(strcmp(cell_of(1, AED_C_ARR), "EIZZ") == 0);
    CHECK(strcmp(cell_of(2, AED_C_RULES), "VFR") == 0);
    CHECK(row_of("EIABC") == 2);
    snprintf(z, sizeof z, "%s", cell_of(2, AED_C_PLACE));
    CHECK(strcmp(z, "GA2") == 0);
    bn_type("b");
    CHECK(!bn_sees("2 to 10 letters")); /* it is only begun */
    shot("new-4-typing");
    bn_wait(1.0);
    CHECK(bn_sees("2 to 10 letters"));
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
    others_text = 1; /* coordinates may be longer than their column */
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
    others_text = 0;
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

/* Where a cell is on the screen (the table is not scrolled sideways). */
static airtab *tab(void) { return sbw_tab_state(bn_w, SBW_SCENARIO); }

static void click_cell(size_t r, aed_col c)
{
    const airtab *t = tab();
    float x = t->cells.x + 40.0f, y = t->cells.y + 24.0f * (float)r + 12.0f - t->ty;
    int i;
    for (i = 0; i < (int)c; i++)
        x += t->wide[i];
    CHECK(y > t->cells.y && y < t->cells.y + t->cells.h);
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
    CHECK(bn_click_on("Type"));
    CHECK(model()->sort == AED_C_TYPE && !model()->sort_down);
    CHECK(strcmp(cell_of(0, AED_C_TYPE), "A21N") == 0 && strcmp(cell_of(24, AED_C_TYPE), "B738") == 0);
    CHECK(aed_document(model(), &now) == 0);
    CHECK(same(&was, &now)); /* the file is as it was */
    sbx_air_free(&now);
    bn_wait(0.6);
    CHECK(bn_click_on("Type"));
    CHECK(strcmp(cell_of(0, AED_C_TYPE), "B738") == 0);
    shot("25-4-sorted");
    bn_wait(0.6);
    CHECK(bn_click_on("More"));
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

/* What each entry of the menus does: "More", the right button on a cell and on the head of a column. */
static void menu(const char *entry)
{
    CHECK(bn_click_on("More"));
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
    menu("Move down");
    CHECK(row_of("EIN101") == 1);
    menu("Move up");
    CHECK(row_of("EIN101") == 0);
    menu("Duplicate");
    CHECK(aed_count(model()) == 4);
    menu("Delete");
    CHECK(aed_count(model()) == 3 && row_of("EIN101") == 0);
    click_cell(1, AED_C_CALLSIGN);
    menu("Copy");
    CHECK(strcmp(bn_clip(), "EIN102") == 0);
    menu("New aircraft below");
    CHECK(aed_count(model()) == 4 && aed_current(model()) != NULL && model()->cur == 2);
    bn_key(NK_KEY_TEXT_UNDO);
    click_cell(1, AED_C_TYPE);
    menu("Change the cell");
    CHECK(tab()->k.ed == AF_CELL);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type("B77W");
    bn_key(NK_KEY_ENTER);
    CHECK(strcmp(cell_of(1, AED_C_TYPE), "B77W") == 0);
    /* the head of a column: sorted, and then the file as well */
    bn_move(tab()->cells.x + 40.0f + tab()->wide[0] + 20.0f, tab()->cells.y - 12.0f);
    bn_press(NK_BUTTON_RIGHT, 1);
    bn_press(NK_BUTTON_RIGHT, 0);
    bn_frames(0);
    shot("menus-head");
    CHECK(bn_click_on("Sort, largest first"));
    bn_wait(0.6);
    CHECK(model()->sort == AED_C_TYPE && model()->sort_down && strcmp(cell_of(0, AED_C_TYPE), "B77W") == 0);
    bn_move(tab()->cells.x + 40.0f + tab()->wide[0] + 20.0f, tab()->cells.y - 12.0f);
    bn_press(NK_BUTTON_RIGHT, 1);
    bn_press(NK_BUTTON_RIGHT, 0);
    bn_frames(0);
    CHECK(bn_click_on("Give the file this order"));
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
    bn_move(tab()->cells.x + 40.0f + tab()->wide[0] + 20.0f, tab()->cells.y - 12.0f);
    bn_press(NK_BUTTON_RIGHT, 1);
    bn_press(NK_BUTTON_RIGHT, 0);
    bn_frames(0);
    CHECK(bn_click_on("Hide this column"));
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
    CHECK(bn_click_on("Show Type"));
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
    CHECK(bn_sees("2 rows copied."));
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
    others_text = 1; /* SAS7 has only coordinates */
    shot("clip-refused");
    {
        bn_text w;
        CHECK(bn_find("An aircraft type, as in", 0, 0, &w) && fabsf(w.r.y - tab()->cursor.y) < 60.0f); /* where it happened */
    }
    others_text = 0;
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
    CHECK(bn_click_on("Fill down"));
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
    head_menu(AED_C_CALLSIGN, "Sort, smallest first");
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
    head_menu(AED_C_CALLSIGN, "Give the file this order");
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
    menu("Empty the cells");
    kept("routes emptied", 1, K_DEP "EIN101 A320 stand 101 I EIZZ-EGLL 24000 [] [/v/ first] 2000 +0 do pushback; do taxi A 10L; note slow crew extra\n"
         "RYR202 B738 stand 102 I EIZZ-LEMD 36000 [] [] 4321 +60\n" K_BAW K_ARR K_DLH K_ABC);

    /* rows: away, moved, doubled; a heading is another text */
    click_cell(row_of("RYR202"), AED_C_CALLSIGN);
    rows_down(1);
    CHECK(bn_click_on("Delete"));
    bn_wait(0.6);
    kept("two deleted", 1, K_DEP K_EIN K_ARR K_DLH K_ABC);
    click_cell(row_of("BAW303"), AED_C_CALLSIGN);
    menu("Move down");
    kept("moved below the heading", 1, K_DEP K_EIN K_RYR K_ARR K_BAW K_DLH K_ABC);
    click_cell(row_of("DLH404"), AED_C_CALLSIGN);
    CHECK(bn_click_on("Duplicate"));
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
    others_text = 1; /* coordinates may be longer than their column */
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
    CHECK(bn_click_on("New aircraft here"));
    CHECK(aed_count(model()) == 4 && aed_current(model())->at == SBX_AT_POSITION);
    others_text = 0;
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
    CHECK(bn_click_on("Time line"));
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
    CHECK(bn_click_on("Table"));
    bn_wait(0.6);
    CHECK(strcmp(cell_of(0, AED_C_AFTER), "") == 0);
    bn_close();
}

/* What cannot be done says why, on hover and in the status line when it is clicked all the same. */
static void grey(void)
{
    bn_text b;
    begin_eizz(1360, 860, 1.0f);
    CHECK(bn_click_on("Load into session"));
    CHECK(bn_sees("This window was opened without a network."));
    shot("grey-click");
    CHECK(bn_find("Fill down", 1, 0, &b));
    bn_move(b.r.x + 5.0f, b.r.y + 5.0f);
    bn_wait(1.5);
    CHECK(bn_sees("Choose several rows first"));
    shot("grey-hover");
    bn_close();
    bn_open(1360, 860, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_reset(); /* it is on, but there is no session */
    bn_wait(0.3);
    sbw_go(bn_w, SBW_SCENARIO);
    bn_frames(3);
    CHECK(bn_click_on("Begin"));
    bn_wait(0.6);
    {
        int n = desk_sent();
        CHECK(bn_click_on("Load into session"));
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

static const char *const ONE[] = {"EIN101", "A320", "104", "IFR", "", "EGLL", "FL240", "PESIT UN16", NULL};

/* The panel of one aircraft: every field, headings, the first commands. */
static void details(void)
{
    const sbx_acdef *d;
    size_t n;
    begin_eizz(1360, 860, 1.0f);
    row(ONE);
    bn_key(NK_KEY_UP);
    fill("Callsign", "EIN7KP");
    bn_key(NK_KEY_TAB);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type("b738");
    bn_key(NK_KEY_ENTER);
    d = aed_current(model());
    CHECK(strcmp(d->callsign, "EIN7KP") == 0 && strcmp(d->type, "B738") == 0);
    CHECK(bn_click_on("Final"));
    bn_wait(0.3);
    d = aed_current(model());
    CHECK(d->at == SBX_AT_FINAL);
    shot("one-to-final");
    fill("Height", "3000");
    bn_key(NK_KEY_ENTER);
    fill("Speed", "180");
    bn_key(NK_KEY_ENTER);
    d = aed_current(model());
    CHECK(d->have_alt && d->alt_ft == 3000.0 && d->have_speed && d->speed_kt == 180.0);
    CHECK(bn_click_on("Radial"));
    bn_wait(0.3);
    CHECK(aed_current(model())->at == SBX_AT_RADIAL);
    shot("one-radial");
    others_text = 1;
    CHECK(bn_click_on("Free"));
    bn_wait(0.3);
    CHECK(aed_current(model())->at == SBX_AT_POSITION);
    shot("one-free");
    others_text = 0;
    CHECK(bn_click_on("Stand"));
    bn_wait(0.3);
    CHECK(aed_current(model())->at == SBX_AT_PARKING);
    /* what is typed stays when the focus goes elsewhere */
    fill("Remarks", "/v/ student one");
    CHECK(bn_click_on("Table"));
    CHECK(strcmp(aed_current(model())->remarks, "/v/ student one") == 0);
    fill("After", "2:30");
    bn_key(NK_KEY_ENTER);
    CHECK(aed_current(model())->delay_s == 150);
    /* a stand from the list, which says who is on them */
    bn_wait(0.5);
    {
        bn_text t;
        CHECK(bn_find("Next free", 1, 0, &t));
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
    CHECK(bn_click_on("More"));
    CHECK(bn_click_on("New heading below"));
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
    panel("Problems");
    bn_wait(0.3);
    shot("trouble-2-list");
    for (i = 0; i < model()->issues.n && model()->issues.v[i].code != SBX_I_SAME_SPOT; i++)
        ;
    CHECK(i < model()->issues.n);
    if (i < model()->issues.n) {
        char label[80];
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
    CHECK(bn_sees("fixes a problem"));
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
    CHECK(bn_click_on("Begin"));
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
    CHECK(bn_click_on("Bring it back"));
    bn_wait(0.3);
    CHECK(aed_dirty(model()));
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
        CHECK(sbx_place_parking(&x, desk_apt(1), "102", why, sizeof why) == 0);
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
    CHECK(bn_click_on("From the server"));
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
    CHECK(bn_click_on("Load into session"));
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
    CHECK(bn_click_on("Load into session"));
    bn_wait(0.2);
    shot("library-loading");
    CHECK(bn_click_on("Airport"));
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
    CHECK(bn_click_on("Take the session's aircraft"));
    bn_wait(0.5);
    CHECK(aed_count(model()) == (size_t)desk_nac && aed_dirty(model()));
    for (i = 0; i < desk_nac; i++)
        CHECK(row_of(desk_ac[i].callsign) < model()->nview);
    others_text = 1;
    shot("library-taken");
    others_text = 0;
    /* there is work now: taking them once more asks */
    panel("Scenario");
    bn_move(1260.0f, 700.0f);
    bn_wheel(-30.0f);
    bn_frames(3);
    CHECK(bn_click_on("Take the session's aircraft"));
    bn_wait(0.3);
    CHECK(bn_sees("Cancel"));
    bn_chord(GK_ESC, 0);
    bn_close();
}

static void look(void)
{
    int i;
    begin_eizz(1360, 860, 1.0f);
    CHECK(bn_click_on("Add many"));
    bn_wait(0.3);
    shot("many-1");
    CHECK(bn_click_on("Add these"));
    bn_wait(0.5);
    CHECK(bn_click_on("Arrivals"));
    bn_wait(0.3);
    shot("many-2");
    { /* they are further out than what is seen: one click there, and back when they are added and the panel is left */
        sbv_view v = *sbc_view(sbx_air_map(tab()));
        bn_text far;
        CHECK(bn_find("new ones further out", 0, 0, &far));
        bn_click(far.r.x + 5.0f, far.r.y + 5.0f);
        bn_wait(0.6);
        CHECK(!bn_sees("new ones further out"));
        CHECK(sbc_view(sbx_air_map(tab()))->ppf < v.ppf);
        shot("many-2-far");
        panel("Aircraft");
        bn_wait(0.6);
        CHECK(fabs(sbc_view(sbx_air_map(tab()))->ppf / v.ppf - 1.0) < 1e-6 && fabs(sbc_view(sbx_air_map(tab()))->cx - v.cx) < 5.0);
        panel("Add many");
        bn_wait(0.6);
    }
    CHECK(bn_click_on("Add these"));
    bn_wait(0.5);
    CHECK(bn_click_on("Circuits"));
    bn_wait(0.3);
    shot("many-3");
    CHECK(bn_click_on("Add these"));
    bn_wait(0.5);
    panel("Aircraft");
    bn_wait(0.5);
    shot("one-many");
    bn_key(NK_KEY_UP);
    bn_key(NK_KEY_UP);
    bn_wait(0.5);
    shot("one-final");
    CHECK(bn_click_on("Field"));
    bn_wait(0.5);
    shot("one-beyond");
    { /* the arrow at the edge leads to it */
        bn_text far;
        double px, py;
        const struct nk_rect m = tab()->map;
        CHECK(bn_find(" nm away", 0, 0, &far));
        bn_click(far.r.x + 5.0f, far.r.y + 5.0f);
        bn_wait(0.6);
        CHECK(!bn_sees(" nm away"));
        sbv_screen(sbc_view(sbx_air_map(tab())), sbc_xy(sbx_air_map(tab()), aed_current(model())->pos), &px, &py);
        CHECK(px > m.x && px < m.x + m.w && py > m.y && py < m.y + m.h);
        CHECK(bn_click_on("Field"));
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
        char z[40];
        for (i2 = 0; i2 < model()->nview; i2++)
            ac += aed_marked(model(), i2) && aed_aircraft(model(), i2) != NULL;
        CHECK(model()->nmark == 3 && ac == 2); /* a heading is among them, and is not counted */
        snprintf(z, sizeof z, "%u chosen", (unsigned)ac);
        CHECK(bn_count(z) == 1 && !bn_sees("3 chosen"));
        snprintf(z, sizeof z, "%u aircraft chosen", (unsigned)ac);
        CHECK(bn_count(z) == 1);
    }
    CHECK(bn_click_on("Time line"));
    bn_wait(0.5);
    shot("times");
    panel("Scenario");
    bn_wait(0.5);
    shot("file");
    CHECK(bn_click_on("Problems"));
    bn_wait(0.5);
    shot("problems");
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
    details();
    trouble();
    unsaved();
    library();
    grey();
    look();
    (void)plat_remove_tree(dir);
}

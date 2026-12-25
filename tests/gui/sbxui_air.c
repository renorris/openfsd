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
#include "sbxui.h"
#include "sweatbox/native.h"

static const char *shots;
static char dir[400];
static int others_text; /* names in it are not the test's: they may be too long */

static void shot(const char *name)
{
    char z[600];
    CHECK(bn_cut_text() == 0);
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
    static char z[AED_CELL];
    z[0] = '\0';
    aed_get(model(), row, c, z, sizeof z);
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
    look();
    (void)plat_remove_tree(dir);
}

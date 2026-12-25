/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox window driven like a person does, without a display (bench.h,
 * desk.h): make sbx-check. With a directory it leaves pictures there. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "bench.h"
#include "desk.h"
#include "sbxui.h"
#include "gui/sbxcanvas.h"
#include "gui/ui_sbxctl.h"
#include "sweatbox/native.h"

static const char *shots;

static void shot(const char *name)
{
    char z[600];
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%s/%s.png", shots, name);
    (void)bn_shot(z);
}

/* Pictures of real airports: sbxui DIR FILE... */
static void airports(int n, char **file)
{
    int i, k;
    for (i = 0; i < n; i++) {
        static const struct {
            const char *name;
            double by;
        } view[] = {{"all", 1.0}, {"near", 4.0}, {"close", 14.0}, {"far", 0.25}};
        for (k = 0; k < 4; k++) {
            buf b;
            FILE *f = fopen(file[i], "rb");
            char z[600], t[4096];
            sbx_apt a;
            sbc *c;
            size_t got;
            const char *leaf = strrchr(file[i], '/') != NULL ? strrchr(file[i], '/') + 1 : file[i];
            buf_init(&b, SBX_FILE_MAX);
            while (f != NULL && (got = fread(t, 1, sizeof t, f)) > 0)
                buf_put(&b, t, got);
            if (f == NULL || sbx_airport_read(slice_make(b.p, b.len), &a, NULL, NULL) != 0) {
                fprintf(stderr, "cannot read %s\n", file[i]);
                bn_fails++;
                return;
            }
            fclose(f);
            buf_free(&b);
            bn_open(1280, 800, 1.0f, "");
            c = sbc_new();
            (void)sbc_airport(c, &a);
            bn_canvas(c);
            if (view[k].by > 1.0 || view[k].by < 1.0) {
                sbx_pt mid = {0, 0};
                (void)sbx_apt_centre(&a, &mid);
                sbc_look(c, mid, 1280.0 / sbc_view(c)->ppf / SBV_FT_PER_NM / view[k].by);
                bn_canvas(c);
            }
            snprintf(z, sizeof z, "%s-%s", leaf, view[k].name);
            shot(z);
            printf("%s: %u vertices\n", z, (unsigned)bn_vertices());
            bn_close();
            sbc_free(c);
            sbx_apt_free(&a);
        }
    }
}

/* ---- the map -------------------------------------------------------------------------- */

static int overlap(struct nk_rect a, struct nk_rect b)
{
    return a.x < b.x + b.w && a.x + a.w > b.x && a.y < b.y + b.h && a.y + a.h > b.y;
}

/* A canvas of its own over the whole of a window, to look at closely. */
static void test_canvas(void)
{
    static const char *const RUNWAYS[] = {"10L", "28R", "10R", "28L", "19", "01"};
    sbx_pt mid = desk_at(0, 0);
    bn_text t;
    int i, rich, step;
    for (rich = 0; rich < 2; rich++) {
        sbc *c = sbc_new();
        double all;
        bn_open(1280, 800, 1.0f, "");
        /* asked for before the canvas has a size, it is right in the first frame */
        CHECK(sbc_airport(c, desk_apt(rich)) == 0);
        bn_canvas(c);
        all = sbc_view(c)->ppf;
        CHECK(all * 10400 > 1280 * 0.5 && all * 8000 > 800 * 0.8);
        sbc_fit_airport(c);
        bn_canvas(c);
        CHECK(sbc_view(c)->ppf == all);
        sbc_free(c);
        c = sbc_new();
        CHECK(sbc_airport(c, desk_apt(rich)) == 0);
        sbc_look(c, mid, 2.0);
        bn_canvas(c);
        CHECK(fabs(sbc_view(c)->ppf * 2.0 * SBV_FT_PER_NM - 800.0) < 1.0);
        /* from close up to far out: names of taxiways are not on runways, no name is on a
         * stand, and runways have all their numbers or none */
        for (step = 0; step < 46; step++) {
            int seen = 0;
            sbc_look(c, mid, 0.25 * pow(1.12, step));
            bn_canvas(c);
            for (i = 0; bn_find("", 0, i, &t); i++) {
                int k, runway = 0;
                size_t s;
                for (k = 0; k < 6; k++)
                    runway |= strcmp(t.text, RUNWAYS[k]) == 0;
                seen += runway;
                for (s = 0; s < desk_apt(rich)->ns; s++) {
                    const sbx_surface *q = &desk_apt(rich)->s[s];
                    double x0, y0, x1, y1;
                    size_t j;
                    if (q->kind == SBX_PARKING && sbc_view(c)->ppf > 0.05) {
                        sbv_screen(sbc_view(c), sbc_xy(c, q->pt[0]), &x0, &y0);
                        CHECK(!overlap(t.r, nk_rect((float)x0 - 2.0f, (float)y0 - 2.0f, 4.0f, 4.0f)));
                    }
                    if (q->kind != SBX_RUNWAY || runway || strstr(t.text, " ft") || strstr(t.text, " nm"))
                        continue;
                    for (j = 0; j + 1u < q->npt; j++) {
                        sbv_rect r;
                        r.x = t.r.x;
                        r.y = t.r.y;
                        r.w = t.r.w;
                        r.h = t.r.h;
                        sbv_screen(sbc_view(c), sbc_xy(c, q->pt[j]), &x0, &y0);
                        sbv_screen(sbc_view(c), sbc_xy(c, q->pt[j + 1u]), &x1, &y1);
                        CHECK(!sbv_band_meets(x0, y0, x1, y1, 50.0 * sbc_view(c)->ppf, r));
                    }
                }
            }
            if (sbc_view(c)->ppf * 12000 < 700.0) /* all of it is in view */
                CHECK(seen == 6 || (seen == 0 && bn_count("EIZZ") == 1));
        }
        bn_close();
        sbc_free(c);
    }
}

/* ---- the window's own files ------------------------------------------------------------ */

static void test_dir(void)
{
    /* nothing is written before a setting changes, so these need not be there */
    bn_open(1000, 700, 1.0f, "");
    CHECK(strcmp(sbw_dir(bn_w), "") == 0);
    bn_close();
    bn_open(1000, 700, 1.0f, "/nowhere/of client/sweatbox.conf");
    CHECK(strcmp(sbw_dir(bn_w), "/nowhere/of client") == 0);
    bn_close();
    bn_open(1000, 700, 1.0f, "sweatbox.conf");
    CHECK(strcmp(sbw_dir(bn_w), ".") == 0);
    bn_close();
}

/* ---- the Control tab ---- */

static void control(int w, int h, float scale, int n)
{
    bn_open(w, h, scale, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(n);
    bn_frames(8);
}

static void test_control(void)
{
    int n;
    control(1360, 860, 1.0f, 16);
    shot("control");
    CHECK(bn_sees("4 aircraft wait for you"));
    /* an aircraft is selected and told something by a click */
    CHECK(bn_click_on("EIN12A"));
    bn_wait(0.5);
    shot("holding");
    n = desk_sent();
    CHECK(bn_click_on("Take off"));
    CHECK(desk_sent() == n + 1);
    CHECK(strcmp(desk_last(), "EIN12A: cto") == 0);
    /* on downwind, out of the map's view: a pointer at its edge goes there */
    bn_click_on("EIABC");
    bn_wait(0.5);
    shot("downwind");
    CHECK(bn_sees("EIABC 1.") && bn_sees(" nm"));
    bn_click_on("EIXYZ");
    bn_wait(0.5);
    shot("flying");
    CHECK(bn_cut_text() == 0);
    bn_close();
}

/* Where a place of the made-up airport is on the screen. */
static void on_map(double e, double n, float *x, float *y)
{
    const ctl *t = sbw_tab_state(bn_w, SBW_CONTROL);
    double px, py;
    sbv_screen(sbc_view(t->c), sbc_xy(t->c, desk_at(e, n)), &px, &py);
    *x = (float)px;
    *y = (float)py;
}

static void click_map(double e, double n, int button)
{
    float x, y;
    on_map(e, n, &x, &y);
    if (button == 0)
        bn_click(x, y);
    else {
        bn_move(x, y);
        bn_press(1, 1);
        bn_press(1, 0);
        bn_frames(0);
    }
}

static const char *cmd_line(void) { return ((ctl *)sbw_tab_state(bn_w, SBW_CONTROL))->line; }
static ctl *tab(void) { return sbw_tab_state(bn_w, SBW_CONTROL); }

/* Wait until an aircraft of the real simulation is in this state, at most so many seconds of the window. */
static v2_sbx_aircraft *until(const char *cs, int st, double most)
{
    double end = bn_now + most;
    v2_sbx_aircraft *a = desk_find(cs);
    while (bn_now < end && ((a = desk_find(cs)) == NULL || a->st != st))
        bn_frames(6);
    CHECK(a != NULL && a->st == st);
    if (a == NULL || a->st != st)
        printf("%s: wanted status %d, it is %s (%d)\n", cs, st, a ? a->status : "gone", a ? a->st : -1);
    return a;
}

/* The real simulation behind the real window: an aircraft is put on a stand,
 * taxied by clicking, takes off, goes round and lands. */
static void test_flight(void)
{
    const v2_sbx_aircraft *a;
    char cs[11];
    control(1360, 860, 1.0f, 0);
    desk_fly(20.0);
    bn_wait(0.5);
    /* a new one: on a stand, by a click on the map */
    CHECK(bn_click_on("Add"));
    CHECK(bn_sees("Add: click a stand"));
    click_map(-2000, -540, 0);
    CHECK(strncmp(desk_last(), "add i l j @", 11) == 0);
    bn_wait(0.5);
    CHECK(desk_nac == 1);
    shot("add-stand");
    if (desk_nac != 1) {
        printf("add: %s\n", desk_last());
        bn_close();
        return;
    }
    snprintf(cs, sizeof cs, "%s", desk_ac[0].callsign);
    bn_chord(GK_ESC, 0);
    CHECK(!bn_sees("Add: click a stand"));
    /* it is selected on the list; Taxi begins the instruction, clicks go on with it */
    CHECK(bn_click_on(cs));
    bn_wait(0.5);
    CHECK(bn_click_on("Taxi\xe2\x80\xa6"));
    CHECK(strcmp(cmd_line(), "taxi ") == 0);
    CHECK(bn_sees("Taxi: click the way, a runway or a stand"));
    click_map(2000, 1700, 0);   /* along A */
    CHECK(strncmp(cmd_line(), "taxi ", 5) == 0 && strlen(cmd_line()) > 5u);
    click_map(4500, 2600, 0);   /* the runway, at its 28R end */
    printf("by clicking: %s\n", cmd_line());
    CHECK(strstr(cmd_line(), "28r") != NULL);
    CHECK(tab()->planned == 1);
    CHECK(bn_sees("hold short 28R"));
    shot("taxi");
    /* the crossing runway is a place to hold short of: a click there, and back */
    CHECK(tab()->ncross == 1);
    if (tab()->ncross == 1) {
        const ctl *t = tab();
        double x, y;
        sbv_screen(sbc_view(t->c), sbc_xy(t->c, t->cross[0].at), &x, &y);
        bn_click((float)x, (float)y);
        CHECK(strstr(cmd_line(), " hs ") != NULL);
        CHECK(tab()->planned == 1 && tab()->plan.nhold == 2);
        shot("taxi-hold");
        bn_click((float)x, (float)y);
        CHECK(strstr(cmd_line(), " hs ") == NULL);
    }
    bn_key(NK_KEY_ENTER);
    CHECK(strstr(desk_last(), ": taxi ") != NULL);
    CHECK(cmd_line()[0] == '\0');
    a = until(cs, SBX_ST_HOLD_SHORT, 60.0);
    if (a == NULL)
        return;
    bn_wait(0.5);
    CHECK(bn_sees("Line up"));
    CHECK(bn_click_on("Take off, left traffic"));
    CHECK(strstr(desk_last(), ": ctomlt") != NULL);
    until(cs, SBX_ST_DOWNWIND, 60.0);
    bn_wait(0.5);
    shot("pattern");
    CHECK(bn_click_on("Turn base"));
    until(cs, SBX_ST_FINAL, 60.0);
    bn_wait(0.5);
    CHECK(bn_click_on("Full stop"));
    until(cs, SBX_ST_CLEAR, 60.0);
    bn_wait(0.5);
    shot("landed");
    /* and to a stand, with a right click on it from the map */
    click_map(-2000, 600, 1);
    printf("to a stand: %s\n", cmd_line());
    CHECK(strstr(cmd_line(), "taxi ") != NULL && strchr(cmd_line(), '@') != NULL);
    CHECK(tab()->planned == 1);
    if (tab()->planned != 1)
        printf("no way: %s\n", tab()->plan_err);
    CHECK(bn_cut_text() == 0);
    bn_close();
}

/* The runways' numbers are always there and never move for aircraft, whose tags go around them. */
static void test_numbers(void)
{
    static const char *const RUNWAYS[] = {"10L", "28R", "10R", "28L", "19", "1"};
    static struct nk_rect at[2][40][6];
    static unsigned char seen[2][40][6];
    int pass, step, i, k, ends = 0;
    ctl *t;
    control(1360, 860, 1.0f, 40);
    desk_session[0].paused = 1;
    desk_tell();
    bn_wait(0.5);
    t = tab();
    CHECK(t->npose == 40);
    shot("numbers");
    for (pass = 0; pass < 2; pass++) {
        if (pass == 0) { /* alone */
            while (desk_nac > 0)
                desk_forget(desk_ac[0].session);
        } else {
            desk_scene(40);
            desk_session[0].paused = 1;
        }
        bn_wait(0.5);
        if (pass == 1)
            ctl_select(t, desk_find("EIN12A")->session, 0);
        for (step = 0; step < 40; step++) {
            double ppf;
            bn_text q;
            sbc_look(t->c, desk_at(0, 0), 0.6 * pow(1.1, step));
            bn_frames(2);
            ppf = sbc_view(t->c)->ppf;
            if (ppf * 10400.0 < 200.0)
                break;
            for (i = 0; bn_find("", 0, i, &q); i++)
                for (k = 0; k < 6; k++)
                    if (strcmp(q.text, RUNWAYS[k]) == 0 && q.r.x > 320.0f && q.r.x < 1060.0f && q.r.y > 84.0f && q.r.y < 600.0f) {
                        at[pass][step][k] = q.r;
                        seen[pass][step][k] = 1;
                    }
            for (k = 0; k < 6; k++) {
                const sbx_apt *a = desk_apt(1);
                const sbx_surface *s = &a->s[k / 2];
                double x, y;
                sbv_screen(sbc_view(t->c), sbc_xy(t->c, s->pt[k % 2 ? s->npt - 1u : 0]), &x, &y);
                if (x < 345.0 || x > 1035.0 || y < 130.0 || y > 560.0) /* the end is not in view, or at its edge */
                    continue;
                ends++;
                CHECK(seen[pass][step][k]);
            }
            if (pass == 0)
                continue;
            CHECK(memcmp(seen[0][step], seen[1][step], 6) == 0);
            for (k = 0; k < 6; k++) {
                if (!seen[1][step][k])
                    continue;
                CHECK(at[0][step][k].x == at[1][step][k].x && at[0][step][k].y == at[1][step][k].y);
                for (i = 0; bn_find("", 0, i, &q); i++) /* nothing is written over it */
                    if (strcmp(q.text, RUNWAYS[k]) != 0 && q.r.x > 320.0f && q.r.x < 1060.0f)
                        CHECK(!overlap(q.r, at[1][step][k]));
            }
            if (step == 12)
                shot("numbers-far");
            if (step == 22)
                shot("numbers-farther");
        }
        CHECK(step > 20);
    }
    CHECK(ends > 150);
    bn_close();
}

/* What the window shows twice in a row when nothing happens is the same. */
static int still(void)
{
    uint64_t h;
    bn_frames(2);
    h = bn_hash();
    bn_frames(1);
    if (bn_hash() != h)
        return 0;
    bn_frames(7);
    return bn_hash() == h;
}

/* Errors: at the map, on the list, in the panel; edited and sent again. */
static void test_errors(void)
{
    bn_text a, b;
    control(1360, 860, 1.0f, 16);
    desk_session[0].paused = 1; /* nothing moves */
    desk_tell();
    bn_click_on("EIN12A");
    bn_wait(0.5);
    CHECK(bn_find("Take off", 1, 0, &a));
    desk_refuse("cto", "No, the runway is not clear.");
    bn_type("cto 270");
    CHECK(bn_find("Take off", 1, 0, &b) && a.r.y == b.r.y);
    bn_key(NK_KEY_ENTER);
    CHECK(strcmp(desk_last(), "EIN12A: cto 270") == 0);
    bn_wait(0.3);
    CHECK(bn_count("No, the runway is not clear.") >= 3);
    shot("error");
    CHECK(bn_find("Take off", 1, 0, &b) && a.r.x == b.r.x && a.r.y == b.r.y); /* nothing moved for it */
    CHECK(still());
    CHECK(bn_click_on("Edit again"));
    CHECK(strcmp(cmd_line(), "cto 270") == 0);
    CHECK(sbw_focused(bn_w) == EDIT_CMD);
    bn_key(NK_KEY_BACKSPACE); /* the cursor is at the end */
    CHECK(strcmp(cmd_line(), "cto 27") == 0);
    bn_type("5");
    bn_key(NK_KEY_ENTER);
    CHECK(strcmp(desk_last(), "EIN12A: cto 275") == 0);
    bn_wait(0.3);
    CHECK(tab()->nerr == 0 && !tab()->toast_on); /* put right: it goes away */
    /* a line that is refused here already */
    bn_type("NOBODY, cto");
    bn_key(NK_KEY_ENTER);
    CHECK(tab()->toast_on);
    CHECK(bn_sees("There is no NOBODY in this session."));
    bn_chord(GK_ESC, 0);
    CHECK(!tab()->toast_on);
    bn_close();
}

/* The command line by the keyboard alone. */
static void test_keys(void)
{
    int n;
    control(1360, 860, 1.0f, 16);
    /* typing goes to it without a click */
    bn_type("ct");
    CHECK(strcmp(cmd_line(), "ct") == 0 && sbw_focused(bn_w) == EDIT_CMD);
    CHECK(tab()->hint.n >= 4);
    shot("offers");
    bn_key(NK_KEY_DOWN);
    CHECK(tab()->offer == 1);
    CHECK(strcmp(cmd_line(), "ct") == 0);
    bn_key(NK_KEY_UP);
    bn_key(NK_KEY_TAB);
    CHECK(strncmp(cmd_line(), "cto", 3) == 0);
    bn_chord(GK_ESC, 0);
    if (cmd_line()[0]) /* the offers first, then the line */
        bn_chord(GK_ESC, 0);
    CHECK(cmd_line()[0] == '\0');
    /* another aircraft than the one selected, several commands */
    bn_type("ein12a, sq 4321; id");
    n = desk_sent();
    bn_key(NK_KEY_ENTER);
    CHECK(desk_sent() == n + 2);
    CHECK(strcmp(desk_line(-2), "EIN12A: sq 4321") == 0 && strcmp(desk_line(-1), "EIN12A: id") == 0);
    /* history */
    bn_type("p");
    bn_key(NK_KEY_ENTER);
    CHECK(strcmp(desk_last(), "p") == 0);
    bn_wait(0.3);
    CHECK(bn_sees("PAUSED"));
    bn_type("half");
    bn_key(NK_KEY_UP);
    CHECK(strcmp(cmd_line(), "p") == 0);
    bn_key(NK_KEY_UP);
    CHECK(strcmp(cmd_line(), "ein12a, sq 4321; id") == 0);
    bn_key(NK_KEY_DOWN);
    bn_key(NK_KEY_DOWN);
    CHECK(strcmp(cmd_line(), "half") == 0); /* what was being written comes back */
    /* one of the offers taken with the mouse, in the middle of a line: the cursor stays behind it */
    bn_chord(GK_ESC, 0);
    bn_type("ein45p, ct");
    CHECK(bn_click_on("ctomlt"));
    bn_type("x");
    CHECK(strncmp(cmd_line(), "ein45p, ctomltx", 15) == 0);
    bn_chord(GK_ESC, 0);
    if (cmd_line()[0])
        bn_chord(GK_ESC, 0);
    bn_type("half");
    /* shortcuts are not typed, and what is typed is no shortcut */
    n = desk_sent();
    bn_chord('P', GK_MOD_CMD);
    CHECK(desk_sent() == n + 1 && strcmp(desk_last(), "un") == 0);
    CHECK(strcmp(cmd_line(), "half") == 0);
    bn_chord(GK_ESC, 0);
    bn_chord(GK_ESC, 0);
    bn_chord(GK_F1 + 1, 0);
    CHECK(tab()->sel != 0 && sct_waits(ctl_sel(tab())) == 2);
    bn_chord('T', GK_MOD_CMD);
    CHECK(strcmp(cmd_line(), "taxi ") == 0);
    bn_type("a");
    CHECK(strcmp(cmd_line(), "taxi a") == 0);
    bn_close();
}

/* Rows come, go and are sorted while the mouse is over the list. */
static void test_list(void)
{
    ctl *t;
    v2_sbx_aircraft *a;
    bn_text x, y;
    char cs[11];
    control(1000, 620, 1.0f, 16);
    t = tab();
    bn_click_on("Callsign"); /* the other way round, and back */
    bn_move(600.0f, 300.0f);
    bn_frames(3);
    CHECK(strcmp(t->list.row[0].ac.callsign, "WZZ7QT") == 0);
    bn_click_on("Callsign");
    bn_move(600.0f, 300.0f);
    bn_frames(3);
    CHECK(strcmp(t->list.row[0].ac.callsign, "AFR61JK") == 0);
    CHECK(bn_find("EIN12A", 1, 0, &x));
    bn_move(x.r.x + 20.0f, x.r.y + 6.0f);
    bn_frames(2);
    /* two before it go, one comes, one is given another name: under the mouse nothing moves */
    a = desk_find("AFR61JK");
    snprintf(a->callsign, sizeof a->callsign, "ZZZ1");
    desk_ac[desk_nac] = *desk_find("BAW837");
    snprintf(desk_ac[desk_nac].callsign, sizeof desk_ac[0].callsign, "AAA1");
    desk_ac[desk_nac++].session = 999;
    desk_tell();
    bn_wait(0.3);
    CHECK(bn_find("EIN12A", 1, 0, &y) && x.r.y == y.r.y && x.r.x == y.r.x);
    bn_click(x.r.x + 20.0f, x.r.y + 6.0f);
    CHECK(strcmp(t->sel_cs, "EIN12A") == 0);
    /* away from the list it is put in order */
    bn_move(600.0f, 300.0f);
    bn_frames(3);
    CHECK(strcmp(t->list.row[0].ac.callsign, "AAA1") == 0);
    CHECK(strcmp(t->list.row[t->list.n - 1u].ac.callsign, "ZZZ1") == 0);
    CHECK(strcmp(t->sel_cs, "EIN12A") == 0);
    /* scrolled: what is seen stays when rows above it go */
    bn_move(100.0f, 400.0f);
    bn_wheel(-3.0f);
    bn_frames(2);
    CHECK(t->list_y > 0);
    snprintf(cs, sizeof cs, "%s", t->list.row[(int)((float)t->list_y / 38.0f) + 1].ac.callsign);
    bn_move(600.0f, 300.0f);
    bn_frames(2);
    CHECK(bn_find(cs, 1, 0, &x));
    desk_forget(999); /* the first row */
    bn_wait(0.3);
    CHECK(t->list.n == 16);
    CHECK(bn_find(cs, 1, 0, &y) && x.r.y == y.r.y);
    /* the search */
    bn_chord('F', GK_MOD_CMD);
    CHECK(sbw_focused(bn_w) == EDIT_FILTER);
    bn_type("waiting");
    CHECK(t->list.n == 4);
    CHECK(bn_sees("4 of 16"));
    shot("filter");
    bn_close();
}

static void nothing(void *ud, int a) { *(int *)ud = a; }

/* A question with a long text: the buttons are always in view. */
static void test_question(void)
{
    static const struct {
        int w, h;
        float scale;
    } SIZE[] = {{1000, 700, 1.0f}, {1000, 700, 2.0f}, {900, 560, 1.0f}};
    char z[9000];
    size_t i, k, n = 0;
    for (k = 0; k < 3; k++) {
        int got = -2;
        sbw_question q;
        bn_text a, b, c;
        bn_open(SIZE[k].w, SIZE[k].h, SIZE[k].scale, "");
        for (i = 0, n = 0; i < (k == 2 ? 300u : 40u); i++)
            n += (size_t)snprintf(z + n, sizeof z - n, "%sEIN%03dA: the remarks", i ? "\n" : "", (int)i);
        memset(&q, 0, sizeof q);
        q.title = "Export for TWRTrainer?";
        q.text = z;
        q.answer[0] = "Export";
        q.answer[1] = "Cancel";
        q.danger = -1;
        q.done = nothing;
        q.ud = &got;
        sbw_ask(bn_w, &q);
        bn_wait(0.5);
        CHECK(bn_find("Export for TWRTrainer?", 1, 0, &c) && c.r.y > 0);
        CHECK(bn_find("Export", 1, 0, &a) && a.r.y + a.r.h < (float)SIZE[k].h - 20.0f);
        CHECK(bn_find("Cancel", 1, 0, &b) && b.r.y + b.r.h < (float)SIZE[k].h - 20.0f);
        CHECK(bn_sees("EIN000A") && !bn_sees("EIN039A"));
        shot(k == 1 ? "question-2x" : k == 2 ? "question-cut" : "question");
        for (i = 0; i < 12; i++)
            bn_key(NK_KEY_SCROLL_DOWN);
        CHECK(!bn_sees("EIN000A"));
        CHECK(bn_sees(k == 2 ? " more" : "EIN039A"));
        for (i = 0; i < 12; i++)
            bn_key(NK_KEY_SCROLL_UP);
        CHECK(bn_sees("EIN000A"));
        bn_move((float)SIZE[k].w / 2.0f, (float)SIZE[k].h / 2.0f);
        for (i = 0; i < 40; i++)
            bn_wheel(-3.0f);
        CHECK(!bn_sees("EIN000A"));
        CHECK(bn_click_on(k == 1 ? "Cancel" : "Export"));
        CHECK(got == (k == 1 ? 1 : 0));
        CHECK(!bn_sees("Export for TWRTrainer?"));
        bn_close();
    }
}

int main(int argc, char **argv)
{
    shots = argc > 1 ? argv[1] : NULL;
    if (argc > 2) {
        airports(argc - 2, argv + 2);
        return bn_fails != 0;
    }
    test_dir();
    test_canvas();
    test_control();
    test_flight();
    test_numbers();
    test_errors();
    test_keys();
    test_list();
    test_question();
    airport_tab(shots);
    printf("sbxui: %d checks, %d failures\n", bn_checks, bn_fails);
    return bn_fails != 0;
}

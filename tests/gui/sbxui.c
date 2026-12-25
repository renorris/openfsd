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
            float x, y;
            float by;
        } view[] = {{"all", 0, 0, 0}, {"near", 640, 420, 9}, {"close", 640, 420, 16}, {"far", 640, 420, -13}};
        for (k = 0; k < 4; k++) {
            buf b;
            FILE *f = fopen(file[i], "rb");
            char z[600], t[4096];
            sbx_apt a;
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
            sbw_apt_set(bn_w, SBW_APT_SESSION, &a);
            bn_frames(2);
            bn_move(view[k].x, view[k].y);
            if (view[k].by != 0)
                bn_wheel(view[k].by);
            bn_move(-10, -10);
            bn_frames(2);
            snprintf(z, sizeof z, "%s-%s", leaf, view[k].name);
            shot(z);
            printf("%s: %u vertices\n", z, (unsigned)bn_vertices());
            bn_close();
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
    test_question();
    airport_tab(shots);
    printf("sbxui: %d checks, %d failures\n", bn_checks, bn_fails);
    return bn_fails != 0;
}

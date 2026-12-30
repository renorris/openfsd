/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A person at work in the Control tab, against the real simulation: selects an aircraft, reads its panel, moves the mouse there in a
 * tenth to four tenths of a second, and presses. News come once a second, and the window draws only when it would (sbw_next). Each press
 * has to send what the person read there; what came there by itself too late to be read may never be sent. The guard is in ui_sbxctl.c.
 * SBXUI_ONLY=press build/sbxui; SBXUI_STEPS=N for more, SBXUI_SEED=N for another one, SBXUI_SAY=1 says how it went. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bench.h"
#include "desk.h"
#include "gui/input.h"
#include "gui/ui_sbxact.h"
#include "gui/ui_sbxnav.h"
#include "sbxui.h"
#include "text/gui.h"
#include "../unit/nav_world.h"

#define EYE_S 0.3 /* what is new for less than that was not read */

static sbx_apt apt;
static const sbx_nav *nav;
static uint32_t dice;

static ctl *tab(void) { return sbw_tab_state(bn_w, SBW_CONTROL); }

static size_t throw_(size_t n)
{
    dice = dice * 1664525u + 1013904223u;
    return n > 0 ? (dice >> 8) % n : 0;
}

static double between(double a, double b) { return a + (b - a) * (double)throw_(1001) / 1000.0; }

/* ---- the session ------------------------------------------------------------------------------------------- */

static void hear(void *ctx, const char *line)
{
    (void)ctx;
    (void)line;
}

static void sim(const char *line)
{
    int ok = sbx_sim_command(desk_sim(), 0u, line, hear, NULL) == 0;
    if (!ok)
        printf("press: \"%s\" was refused\n", line);
    CHECK(ok);
}

static const char *const NEW[2][10] = {
    {"add i l j 28r 9 a320", "add i l j 28r 4 a320", "add i l j -100 14 5000 a320", "add v s p 28r 4 c172", "add v s p -190 6 1500 c172", "add i l j @104 a320", "add i l j -10 25 9000 b738",
     "add v s h -200 3 1000 r44", "add i h j 28l 6 b77w", "add i l j @101 b738"},
    {"add i l j LUMIX 11000 a320", "add i l j 28r 9 a320", "add i l j GERPA 5000 a320", "add v s p 28r 4 c172", "add v s p -190 6 1500 c172", "add i l j @s1 a320", "add i l j NOLDA 4000 b738",
     "add v s h -200 3 1000 r44", "add i l j -100 18 5000 a320", "add v s p @s2 c172"}};

static void traffic(int data, size_t most)
{
    static size_t k;
    while (sbx_sim_count(desk_sim()) < most)
        sim(NEW[data][k++ % 10u]);
}

static void begin(int data)
{
    char err[200] = "";
    v2_sbx_session *s;
    buf b;
    bn_open(1360, 800, 1.0f, "");
    desk_scene(0);
    desk_fly(1.0);
    s = &desk_session[0];
    if (data) {
        CHECK(sbx_sim_set_airport(desk_sim(), &apt, err, sizeof err) == 0);
        gw_copy(s->icao, sizeof s->icao, apt.icao);
        gw_copy(s->airport, sizeof s->airport, apt.icao);
        desk_airport(&apt);
    }
    bn_net(SBW_ONLINE, NULL);
    bn_wait(1.0);
    if (data) {
        nav = nav_world();
        buf_init(&b, SBX_NAV_FILE_MAX);
        CHECK(nav != NULL && sbx_nav_write(nav, &b) == 0);
        desk_shelve(V2_SBX_F_NAVDATA, "XXDB 2601", (const char *)b.p, b.len);
        CHECK(desk_navdata("XXDB 2601", 0) == 0);
        buf_free(&b);
        bn_wait(0.5);
    }
    traffic(data, 10);
    bn_wait(1.5);
}

static void end(void)
{
    bn_close();
    if (nav != NULL)
        sbx_nav_drop(nav);
    nav = NULL;
}

/* ---- what there is to read ------------------------------------------------------------------------------------ */

typedef struct {
    char label[100], line[100]; /* line "": it asks how */
    float x, y;
} word;

#define WORDS_MAX 16
static struct {
    uint64_t ac;
    word w[WORDS_MAX];
    int n;
} panel;

static void put(const sca_action *a, const char *line)
{
    const char *z = (a->line[0] != '\0' && a->line[strlen(a->line) - 1u] == ' ') || a->what == SCA_ENTERS || a->what == SCA_PLAN || a->what == SCA_CLEARANCE ? bn_ask(a->label) : a->label;
    word *w = &panel.w[panel.n];
    bn_text x;
    int k;
    for (k = 0; bn_find(z, 1, k, &x); k++)
        if (x.r.x > tab()->side_at.x && x.r.y > 130.0f && panel.n < WORDS_MAX) {
            gw_copy(w->label, sizeof w->label, z);
            gw_copy(w->line, sizeof w->line, line);
            w->x = x.r.x + x.r.w / 2.0f;
            w->y = x.r.y + x.r.h / 2.0f;
            panel.n++;
            return;
        }
}

/* The buttons of the panel in the last frame, and what each of them says. */
static void read_panel(void)
{
    const v2_sbx_aircraft *a = ctl_sel(tab());
    sca_action v[SCA_BUTTONS], land[4], w;
    sca_numbers num;
    sca_seen s;
    size_t n, i;
    panel.n = 0;
    panel.ac = tab()->sel;
    if (a == NULL || tab()->act->menu)
        return;
    ctl_seen(tab(), a, &s);
    ctl_numbers(tab(), &num);
    n = sca_actions(&s, v);
    for (i = 0; i < n && !tab()->act->form; i++) {
        (void)sca_with(&s, &v[i], &num, &w);
        put(&w, w.line);
    }
    n = tab()->act->form ? 0 : sca_landings(&s, land);
    for (i = 0; i < n; i++)
        if (land[i].kind != SCT_ON)
            put(&land[i], land[i].line);
    if (sca_go_around(&s, v)) {
        (void)sca_with(&s, v, &num, &w);
        put(&w, w.line);
    }
}

/* What a press at this place says in the last frame. */
static const word *at(float x, float y)
{
    static const word none = {"", "-", 0.0f, 0.0f};
    int i;
    for (i = 0; i < panel.n; i++)
        if (fabsf(panel.w[i].y - y) < 14.0f && (fabsf(panel.w[i].x - x) < 60.0f || (panel.w[i].x > 1180.0f && panel.w[i].x < 1240.0f)))
            return &panel.w[i];
    return &none;
}

/* ---- time ----------------------------------------------------------------------------------------------------- */

static double fastest;     /* the least time between two frames, as long as this machine needs for one */
static float eye_x, eye_y; /* the place that is looked at, */
static char there[100];    /* what a press there says, */
static double there_at;    /* and since when */
static double news_at;     /* the last news */
static double held_until;  /* the network takes its time */

static void frame(double dt)
{
    unsigned long long was = sbxc_get(sbw_box(bn_w))->gen;
    bn_frame_s(dt);
    desk_hold = bn_now + dt < held_until;
    bn_frames(1);
    if (sbxc_get(sbw_box(bn_w))->gen != was)
        news_at = bn_now;
    read_panel();
    if (strcmp(at(eye_x, eye_y)->line, there) != 0) {
        gw_copy(there, sizeof there, at(eye_x, eye_y)->line);
        there_at = bn_now;
    }
}

/* When the window draws again by itself: something moves, or there are news. */
static double by_itself(void)
{
    double next = sbw_next(bn_w, bn_now), news = news_at + 1.001;
    next = next < 0.0 || next > news ? news : next;
    next = held_until > bn_now && next > held_until ? held_until : next;
    return next < bn_now + fastest ? bn_now + fastest : next;
}

static void pass(double until)
{
    while (bn_now < until) {
        double next = by_itself();
        next = next > until ? until : next;
        frame((next < bn_now + fastest ? bn_now + fastest : next) - bn_now + 1e-6);
    }
}

/* The mouse goes there in this time, with a frame every now and then, and is there in the last one. */
static float hand_x = 700.0f, hand_y = 300.0f;
static void reach(float x, float y, double s)
{
    double from = bn_now, step = fastest > 1.0 / 60.0 ? fastest : 1.0 / 60.0;
    float x0 = hand_x, y0 = hand_y;
    while (bn_now + step < from + s) {
        float k = (float)((bn_now + step - from) / s);
        bn_move(x0 + (x - x0) * k, y0 + (y - y0) * k);
        frame(step);
    }
    bn_move(x, y);
    hand_x = x;
    hand_y = y;
}

/* The person looks at that place from now on. */
static void look_at(float x, float y)
{
    eye_x = x;
    eye_y = y;
    gw_copy(there, sizeof there, at(x, y)->line);
    there_at = bn_now;
}

/* ---- presses --------------------------------------------------------------------------------------------------- */

enum { AFTER_SELECT = 0, AFTER_TYPING, AFTER_OPENING, AFTER_COMMAND, ITSELF, CAUSES };
static const char *const CAUSE[CAUSES] = {"just selected", "just typed", "just opened", "right after another command", "nothing of these"};
static struct {
    int presses, right, refused[CAUSES], lost[CAUSES], late, wrong, twice;
} sum;
static double select_at, type_at, open_at, said_at;

static int cause(void)
{
    double t = bn_now - 0.5;
    return said_at > t && said_at >= select_at ? AFTER_COMMAND : type_at > t ? AFTER_TYPING : open_at > t ? AFTER_OPENING : select_at > t ? AFTER_SELECT : ITSELF;
}

static const word *eye_next; /* what will be pressed after this one: the eyes go there at once */

/* A press where the mouse is, for what the person read there: `want`. cs: said to this one. 1: it was said, or its question is open. */
static int press_for(const word *want, const char *cs, const char *how)
{
    char z[120], first[100], now[100], saw[100], line[200];
    int sent = desk_sent(), level, ok, was = tab()->act->form, late, why, loud = getenv("SBXUI_SAY") != NULL ? atoi(getenv("SBXUI_SAY")) : 0;
    const char *said;
    gw_copy(saw, sizeof saw, there); /* in the last frame before it */
    late = strcmp(saw, want->line) != 0;
    if (late && bn_now - there_at >= EYE_S) /* it is something else for so long that the person has seen it */
        return 0;
    gw_copy(line, sizeof line, tab()->line); /* a digit can be there, when its field went as it was typed */
    sbw_say(bn_w, SBW_NOTE, "-");
    bn_press(0, 1);
    frame(fastest);
    why = cause();
    gw_copy(now, sizeof now, there);
    if (eye_next != NULL) {
        eye_x = eye_next->x;
        eye_y = eye_next->y;
        gw_copy(there, sizeof there, eye_next->line);
        there_at = bn_now;
        eye_next = NULL;
    }
    held_until = bn_now + between(0.0, 0.2);
    bn_press(0, 0);
    frame(fastest);
    pass(held_until);
    frame(fastest);
    frame(fastest);
    said = sbw_said(bn_w, &level);
    said = said == NULL || strcmp(said, "-") == 0 ? NULL : said;
    sum.presses++;
    gw_copy(first, sizeof first, want->line);
    first[strcspn(first, ";")] = '\0';
    snprintf(z, sizeof z, "%s: %s", cs, first);
    if (desk_sent() > sent)
        ok = strcmp(desk_line(sent), z) == 0 ? 1 : -1;
    else if (want->line[0] == '\0')
        ok = tab()->act->form != was || ctl_filed_open(tab(), tab()->sel);
    else
        ok = strcmp(tab()->line, line) != 0 ? (strcmp(tab()->line, want->line) == 0 ? 1 : -1) : 0;
    if (ok < 0) {
        sum.wrong++;
        printf("press: %s, \"%s: %s\" was read %s, and \"%s%s\" came of it\n", how, cs, want->line, late ? "a moment before" : "there", desk_sent() > sent ? desk_line(sent) : "", tab()->line);
    } else if (ok) {
        sum.right++;
        said_at = bn_now;
    } else if (late || strcmp(now, want->line) != 0) {
        sum.late++;
        if (loud > 1)
            printf("press: %s, \"%s\" became \"%s\": %s\n", how, want->line, now, said != NULL ? said : "nothing");
    } else {
        ++*(said != NULL ? &sum.refused[why] : &sum.lost[why]);
        if (loud > 1)
            printf("press: %s, \"%s\": %s (%s)\n", how, want->line, said != NULL ? said : "lost", CAUSE[why]);
    }
    CHECK(ok >= 0);
    return ok > 0;
}

static int press(const word *want, const char *how)
{
    char cs[12];
    const v2_sbx_aircraft *a = ctl_sel(tab());
    gw_copy(cs, sizeof cs, a != NULL ? a->callsign : "");
    return a != NULL && press_for(want, cs, how);
}

static void tidy(void)
{
    int i;
    for (i = 0; i < 4 && (tab()->line[0] != '\0' || tab()->act->form || tab()->act->menu || tab()->hdg[0] || tab()->alt[0] || tab()->spd[0]); i++)
        bn_chord(GK_ESC, 0);
    ctl_write(tab(), "");
}

/* Another aircraft, by a click on its row, or on the map. */
static void choose_one(void)
{
    const sbxc_view *v = sbxc_get(sbw_box(bn_w));
    const v2_sbx_aircraft *a;
    bn_text x;
    int i;
    for (i = 0; i < 20; i++) {
        a = &v->ac[throw_(v->nac)];
        if (a->session != tab()->sel && bn_find(a->callsign, 1, 0, &x) && x.r.x < 100.0f)
            break;
    }
    if (i == 20)
        return;
    reach(x.r.x + 20.0f, x.r.y + 6.0f, between(0.1, 0.4));
    bn_press(0, 1);
    frame(fastest);
    select_at = bn_now;
    bn_press(0, 0);
    frame(fastest);
}

static void type(const char *z)
{
    char one[2] = {0, 0};
    for (; *z != '\0'; z++) {
        one[0] = *z;
        bn_rush(1);
        bn_type(one);
        bn_rush(0);
        type_at = bn_now;
        pass(bn_now + between(0.08, 0.2));
    }
}

/* One button of the panel, as it is there now. */
static int see(word *w)
{
    read_panel();
    if (panel.n == 0)
        return 0;
    *w = panel.w[throw_(3) ? 0u : throw_((size_t)panel.n)];
    return 1;
}

static void go(const word *w)
{
    look_at(w->x, w->y);
    reach(w->x, w->y, between(0.1, 0.4));
}

static int go_to(word *w)
{
    if (!see(w))
        return 0;
    go(w);
    return 1;
}

/* The button in a row of the list, of any that waits: what it says to whom. */
static void row_button(void)
{
    const sbxc_view *v = sbxc_get(sbw_box(bn_w));
    size_t i, k = throw_(v->nac);
    for (i = 0; i < v->nac; i++, k++) {
        const v2_sbx_aircraft *a = &v->ac[k % v->nac];
        sca_action act;
        bn_text x, y;
        word w;
        char cs[12];
        int j;
        if (a->waits != V2_SBX_WAITS_YOU || !ctl_first(tab(), a->session, &act) || !bn_find(a->callsign, 1, 0, &x) || x.r.x > 100.0f)
            continue;
        for (j = 0; bn_find(act.label, 1, j, &y) && !(y.r.x < 300.0f && y.r.y > x.r.y && y.r.y < x.r.y + 45.0f); j++) {}
        if (!bn_find(act.label, 1, j, &y))
            continue;
        gw_copy(cs, sizeof cs, a->callsign);
        gw_copy(w.label, sizeof w.label, act.label);
        gw_copy(w.line, sizeof w.line, act.line);
        w.x = y.r.x + y.r.w / 2.0f;
        w.y = y.r.y + y.r.h / 2.0f;
        go(&w);
        gw_copy(there, sizeof there, w.line); /* what is in the panel only: here what comes of it is looked at */
        (void)press_for(&w, cs, "in its row");
        return;
    }
}

static void person(int data, uint32_t seed, int steps, double least_s)
{
    static const text_ref CELL[3] = {TR(gui_sweatbox_aircraft_heading), TR(gui_sweatbox_aircraft_altitude), TR(gui_sweatbox_aircraft_speed)};
    static const char *const NUMBER[3] = {"250", "4000", "180"};
    int i;
    dice = seed * 2654435769u + 1u;
    fastest = least_s;
    begin(data);
    select_at = type_at = open_at = said_at = -10.0;
    for (i = 0; i < steps; i++) {
        size_t what = throw_(12), k;
        word w, next;
        bn_text x;
        traffic(data, 10);
        pass(bn_now + between(0.0, 1.0));
        if (what == 11) {
            row_button();
            tidy();
            continue;
        }
        if (ctl_sel(tab()) == NULL || throw_(4) != 0)
            choose_one();
        if (ctl_sel(tab()) == NULL || !see(&w))
            continue;
        if (what < 3) { /* select, and press */
            go(&w);
            (void)press(&w, "selected and pressed");
        } else if (what < 5) { /* two instructions, one right after the other: both were chosen before */
            (void)see(&next);
            go(&w);
            eye_next = &next;
            if (press(&w, "first of two") && tab()->line[0] == '\0' && !tab()->act->form && strcmp(next.line, w.line) != 0) {
                reach(next.x, next.y, between(0.05, 0.4));
                (void)press(&next, "second of two");
            }
            eye_next = NULL;
        } else if (what < 8) { /* the mouse waits on the button for the moment to press it; or, once it has changed, the finger was on its way */
            int early = what > 5;
            double until = bn_now + between(0.3, early ? 12.0 : 6.0);
            go(&w);
            while (bn_now < until && (!early || strcmp(there, w.line) == 0))
                frame(by_itself() - bn_now);
            if (early && strcmp(there, w.line) != 0)
                pass(bn_now + between(0.0, 0.25));
            (void)press(&w, early ? "waited until it changed" : "waited on it");
        } else if (what == 8) { /* a double click */
            int sent;
            go(&w);
            bn_press(0, 1);
            frame(fastest);
            sent = desk_sent();
            held_until = bn_now + between(0.0, 0.1);
            bn_press(0, 0);
            pass(bn_now + between(0.05, 0.2));
            bn_press(0, 1);
            frame(fastest);
            bn_press(0, 0);
            pass(held_until);
            frame(fastest);
            frame(fastest);
            if (desk_sent() > sent && w.line[0] != '\0') {
                const char *z = strstr(desk_line(sent), ": ");
                int same = z != NULL && strncmp(z + 2, w.line, strcspn(w.line, ";")) == 0;
                sum.twice += same;
                sum.wrong += !same;
                if (!same)
                    printf("press: a double click on \"%s\" sent \"%s\", too\n", w.line, desk_line(sent));
                CHECK(same);
            }
        } else { /* a number, and then a button: that alone, or with an instruction */
            k = throw_(3);
            if (bn_find(text_get(text_lang_now, CELL[k]), 1, 0, &x) && x.r.x > tab()->side_at.x) {
                reach(x.r.x + 12.0f, x.r.y + 24.0f, between(0.1, 0.4));
                bn_press(0, 1);
                frame(fastest);
                bn_press(0, 0);
                frame(fastest);
                open_at = bn_now;
                if (throw_(3) != 0)
                    type(NUMBER[k]);
                if (go_to(&w))
                    (void)press(&w, "a number, and pressed");
            }
        }
        tidy();
    }
    end();
}

void presses(void)
{
    const char *seed = getenv("SBXUI_SEED"), *steps = getenv("SBXUI_STEPS");
    int n = steps != NULL ? atoi(steps) : 60, k, refused = 0, lost = 0;
    uint32_t from = seed != NULL ? (uint32_t)atoi(seed) : 4u;
    CHECK(nav_world_apt(&apt) == 0);
    memset(&sum, 0, sizeof sum);
    person(0, from, n, 1.0 / 60.0);
    person(1, from + 1u, n, 0.05);
    person(1, from + 2u, n, 0.2); /* a slow machine */
    for (k = 0; k < CAUSES; k++) {
        refused += sum.refused[k];
        lost += sum.lost[k];
    }
    CHECK(sum.right * 10 > sum.presses * 9);
    CHECK((refused + lost) * 100 <= sum.presses); /* hardly one in a thousand; nothing wrong at all: see press_for */
    CHECK(sum.twice * 50 <= sum.presses);
    if (getenv("SBXUI_SAY") != NULL) {
        printf("press: %d presses, %d said what was read there; thrown away: %d refused, %d without a word; changed there a moment before: %d; wrong: %d; sent twice: %d\n", sum.presses,
               sum.right, refused, lost, sum.late, sum.wrong, sum.twice);
        for (k = 0; k < CAUSES; k++)
            printf("press:   %-28s %d refused, %d nothing\n", CAUSE[k], sum.refused[k], sum.lost[k]);
    }
    sbx_apt_free(&apt);
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A session with real weather: what it asks for, what it does with it, and that it is the same after going back in time and after saving. And the
 * command `wind`. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "nav_world.h"
#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/wind.h"

/* Done, and the line it answers with. */
#define SAYS(id, line, what)                                                              \
    do {                                                                                  \
        OK(id, line);                                                                     \
        t_checks++;                                                                       \
        if (!play_like(play_said, (what)))                                                \
            t_fail(__FILE__, __LINE__, "\"%s\": \"%s\", want \"%s\"", (line), play_said, (what)); \
    } while (0)
#define NEAR(got, want, within)                                                                  \
    do {                                                                                         \
        double g_ = (got), w_ = (want);                                                          \
        t_checks++;                                                                              \
        if (!(fabs(g_ - w_) <= (within)))                                                        \
            t_fail(__FILE__, __LINE__, "%s is %g, want %g within %g", #got, g_, w_, (double)(within)); \
    } while (0)

#define N_OF(a) (sizeof(a) / sizeof((a)[0]))
#define NOON 1767268800 /* 2026-01-01 12:00 UTC: there is a forecast for it */
#define HOUR 3600

/* A forecast that is another one at every place, altitude and time. */
static sbx_windgrid *forecast(int64_t valid)
{
    const unsigned have[SBX_WG_WHAT] = {(1u << SBX_WG_LEVELS) - 1u, (1u << SBX_WG_LEVELS) - 1u, (1u << SBX_WG_LEVELS) - 1u};
    sbx_windgrid *g = sbx_windgrid_new(valid);
    double k = (double)(valid - NOON) / SBX_WIND_STEP_S;
    unsigned l, i, j;
    T_ASSERT(g != NULL);
    for (l = 0; l < SBX_WG_LEVELS; l++)
        for (i = 0; i < SBX_WG_LATS; i++)
            for (j = 0; j < SBX_WG_LONS; j++) {
                sbx_windgrid_set(g, l, SBX_WG_U, i, j, 8.0 + 2.0 * l + 3.0 * sin(i * 0.3) + k);
                sbx_windgrid_set(g, l, SBX_WG_V, i, j, -5.0 + 4.0 * cos(j * 0.2) + 2.0 * k);
                sbx_windgrid_set(g, l, SBX_WG_T, i, j, 10.0 - 6.0 * l);
            }
    T_EQ_INT(sbx_windgrid_finish(g, have), 0);
    sbx_windgrid_set_made(g, valid - 12 * HOUR);
    return g;
}

static void give(sbx_sim *s, int64_t valid)
{
    sbx_windgrid *g = forecast(valid);
    sbx_sim_wind_grid(s, g);
    sbx_windgrid_drop(g);
}

static int same_air(const sbx_sim *a, const sbx_sim *b, sbx_pt p, double alt)
{
    sbx_air_now x, y;
    int n = sbx_sim_wind_at(a, p, alt, &x);
    return n == sbx_sim_wind_at(b, p, alt, &y) && memcmp(&x, &y, sizeof x) == 0;
}

static void test_wants(void)
{
    sbx_sim *s = play_start(31);
    sbx_wind_need n;
    sbx_air_now o;
    sbx_pt at = play_at(s, play_add(s, "v s p -270 5 2500 C172"))->pos;
    sbx_blow b;
    uint32_t i;
    T_CASE("without real weather nothing is wanted");
    T_EQ_INT(sbx_sim_wind_need(s, NOON + HOUR, &n), 0);
    T_ASSERT(s->st.wind == NULL);
    give(s, NOON);
    sbx_sim_wind_report(s, "EIDW", slice_cstr("EIDW 011230Z 24010KT"), NOON);
    T_ASSERT(s->st.wind == NULL);
    T_CASE("with it: the forecasts before and after now, and the airport's report");
    play_run(s, 10);
    sbx_sim_wind_real(s);
    T_EQ_INT(sbx_sim_wind_need(s, NOON + HOUR, &n), 1);
    T_ASSERT(n.at[0] == NOON && n.at[1] == NOON + 6 * HOUR);
    T_EQ_INT(n.nstation, 1);
    T_EQ_STR(n.station[0], "EIDW");
    T_EQ_INT(sbx_wind_time(&s->st.wind->w, s->st.ms), NOON + HOUR);
    T_ASSERT(!sbx_sim_wind_at(s, at, 2500, &o));
    sbx_sim_wind_missing(s);
    T_ASSERT(play_was_heard(TE(sweatbox_notice_no_forecast)));
    play_heard[0] = '\0';
    sbx_sim_wind_missing(s); /* said once */
    T_EQ_STR(play_heard, "");
    give(s, NOON + 6 * HOUR);
    T_EQ_INT(sbx_sim_wind_need(s, NOON + HOUR, &n), 1);
    T_ASSERT(n.at[0] == NOON && n.at[1] == 0);
    T_ASSERT(sbx_sim_wind_at(s, at, 2500, &o));
    give(s, NOON);
    T_EQ_INT(sbx_sim_wind_need(s, NOON + HOUR, &n), 1);
    T_ASSERT(n.at[0] == 0 && n.at[1] == 0);
    T_CASE("the reports");
    T_EQ_INT(sbx_wind_ground(&s->st.wind->w, &s->st.wind->w.st[0], s->st.ms, &b), SBX_BLOW_ESTIMATE);
    sbx_sim_wind_report(s, "XXNB", slice_cstr("XXNB 011230Z 24010KT"), NOON);     /* nobody wanted it */
    sbx_sim_wind_report(s, "EIDW", slice_cstr("EIDW 011230Z /////KT"), NOON);
    sbx_sim_wind_report(s, "EIDW", slice_cstr("not a report"), NOON);
    T_EQ_INT(sbx_wind_ground(&s->st.wind->w, &s->st.wind->w.st[0], s->st.ms, &b), SBX_BLOW_ESTIMATE);
    sbx_sim_wind_report(s, "EIDW", slice_cstr("EIDW 011230Z 24010G22KT 9999"), NOON);
    T_EQ_INT(sbx_wind_ground(&s->st.wind->w, &s->st.wind->w.st[0], s->st.ms, &b), SBX_BLOW_REPORT);
    T_ASSERT(fabs(b.gust - 12.0) < 1e-9);
    OK(0, "wind");
    T_EQ_INT(play_lines, 2);
    T_CASE("time goes on: the next forecast is wanted, and the oldest is not kept");
    s->st.ms += 5u * HOUR * 1000u;
    i = s->st.wind->w.nst;
    T_EQ_INT(sbx_sim_wind_need(s, NOON + 6 * HOUR, &n), 1);
    T_ASSERT(n.at[0] == NOON + 12 * HOUR && n.at[1] == 0);
    T_EQ_INT(sbx_sim_wind_need(s, NOON + 12 * HOUR - SBX_WIND_AHEAD_S, &n), 1);
    T_ASSERT(n.at[0] == NOON + 12 * HOUR);
    T_EQ_INT(sbx_sim_wind_need(s, NOON + 12 * HOUR - SBX_WIND_AHEAD_S - 1, &n), 1); /* it was told to skip: nobody has that forecast yet */
    T_EQ_INT(n.at[0], 0);
    give(s, NOON + 12 * HOUR);
    T_ASSERT(sbx_windgrid_valid(s->st.wind->w.g[0]) == NOON + 6 * HOUR && sbx_windgrid_valid(s->st.wind->w.g[1]) == NOON + 12 * HOUR);
    T_EQ_INT(s->st.wind->w.nst, i);
    sbx_sim_free(s);
}

static sbx_uv uv_at(const sbx_sim *s, sbx_pt p, double alt)
{
    sbx_air_now o;
    (void)sbx_sim_wind_at(s, p, alt, &o);
    return o.w;
}

static double apart(sbx_uv a, sbx_uv b) { return hypot(a.u - b.u, a.v - b.v); }

/* A session that began so long ago, with the forecasts of then. */
static sbx_sim *weather_of(uint32_t seed, int64_t then)
{
    sbx_sim *s = play_start(seed);
    sbx_wind_need n;
    sbx_sim_wind_source(s, 1);
    sbx_sim_wind_real(s);
    T_EQ_INT(sbx_sim_wind_need(s, then, &n), 1);
    give(s, sbx_wind_step(then));
    give(s, sbx_wind_step(then) + 6 * HOUR);
    return s;
}

/* What nobody has set is real: at every altitude and on the ground. */
static void test_rule(void)
{
    static const double std[] = {3000, 6000, 9000, 12000, 18000, 24000, 30000, 34000, 39000};
    sbx_sim *s = weather_of(36, NOON + HOUR), *real = weather_of(36, NOON + HOUR);
    sbx_pt at = sbx_offset(play_at(s, play_add(s, "v s p -270 5 2500 C172"))->pos, 40.0, 3.0), far = sbx_offset(at, 0.0, 200.0);
    sbx_uv h;
    sbx_wind_view v;
    double alt, off = 0.0;
    size_t i;
    T_CASE("one altitude by hand is that one, and the wind changes evenly from there to the forecast at the next ones");
    OK(0, "wind fl300 280/90");
    h = sbx_uv_from(to_true(s, 280), 90.0);
    NEAR(apart(uv_at(s, at, 30000.0), h), 0.0, 1e-6);
    for (alt = 0.0; alt < 50000.0; alt += 250.0) {
        sbx_uv was = uv_at(real, at, alt), is = uv_at(s, at, alt);
        if (alt <= 24000.0 || alt >= 34000.0)
            off = fmax(off, apart(was, is));
    }
    T_ASSERT(off <= 0.0);
    for (i = 1; i < 4; i++) {
        sbx_uv lo = uv_at(real, at, 24000.0), hi = uv_at(real, at, 34000.0), a = uv_at(s, at, 24000.0 + 1500.0 * (double)i), b = uv_at(s, at, 30000.0 + 1000.0 * (double)i);
        NEAR(a.u, lo.u + (h.u - lo.u) * (double)i / 4.0, 1e-6);
        NEAR(b.v, h.v + (hi.v - h.v) * (double)i / 4.0, 1e-6);
    }
    NEAR(apart(uv_at(s, far, 30000.0), h), 0.0, 1e-6); /* everywhere */
    T_CASE("two next to each other: evenly from the one to the other. And an altitude between the standard ones");
    OK(0, "wind fl340 280/50");
    NEAR(apart(uv_at(s, at, 32000.0), sbx_uv_from(to_true(s, 280), 70.0)), 0.0, 1e-6);
    NEAR(apart(uv_at(s, at, 39000.0), uv_at(real, at, 39000.0)), 0.0, 0.0);
    OK(0, "wind fl340 real");
    OK(0, "wind fl300 off");
    OK(0, "wind 9500 200/40");
    NEAR(apart(uv_at(s, at, 9500.0), sbx_uv_from(to_true(s, 200), 40.0)), 0.0, 1e-6);
    NEAR(apart(uv_at(s, at, 6000.0), uv_at(real, at, 6000.0)), 0.0, 0.0);
    NEAR(apart(uv_at(s, at, 12000.0), uv_at(real, at, 12000.0)), 0.0, 0.0);
    T_CASE("the lowest of them: evenly down to the ground");
    OK(0, "wind 9500 real");
    OK(0, "wind 3000 200/40");
    NEAR(apart(uv_at(s, at, 3000.0), sbx_uv_from(to_true(s, 200), 40.0)), 0.0, 1e-6);
    NEAR(apart(uv_at(s, at, sim_field(s)), uv_at(real, at, sim_field(s))), 0.0, 1e-6);
    NEAR(apart(uv_at(s, at, 6000.0), uv_at(real, at, 6000.0)), 0.0, 0.0);
    OK(0, "wind 3000 real");
    for (alt = 0.0; alt < 50000.0; alt += 250.0)
        off = fmax(off, apart(uv_at(real, at, alt), uv_at(s, at, alt)));
    T_ASSERT(off <= 0.0);
    T_CASE("the ground by hand: real above it");
    OK(0, "wind 100/25");
    NEAR(apart(uv_at(s, at, sim_field(s)), sbx_uv_from(to_true(s, 100), 25.0)), 0.0, 1e-6);
    for (i = 0; i < N_OF(std); i++)
        NEAR(apart(uv_at(s, at, std[i]), uv_at(real, at, std[i])), 0.0, 0.0);
    T_CASE("the real wind back at one airport only");
    OK(0, "wind EIDW real");
    NEAR(apart(uv_at(s, at, sim_field(s)), uv_at(real, at, sim_field(s))), 0.0, 1e-6);
    OK(0, "wind EIDW 90/9");
    OK(0, "wind EIDW off");
    NEAR(apart(uv_at(s, at, sim_field(s)), uv_at(real, at, sim_field(s))), 0.0, 1e-6);
    OK(0, "wind 120/12"); /* everywhere again */
    NEAR(apart(uv_at(s, at, sim_field(s)), sbx_uv_from(to_true(s, 120), 12.0)), 0.0, 1e-6);
    T_CASE("what a window shows of it");
    OK(0, "wind fl240 270/200 fl350 none 5000 90/10");
    sbx_sim_wind_view(s, "", &v);
    T_ASSERT(v.real && v.ground == SBX_BLOW_HAND && v.lack == SBX_WIND_THERE && v.report == 0);
    T_EQ_INT(v.made, NOON - 6 * HOUR);
    T_EQ_INT(v.nrow, 11);
    T_ASSERT(v.row[0].ft == 3000 && !v.row[0].hand && v.row[1].ft == 5000 && v.row[1].hand && v.row[1].dir == 90 && v.row[1].kt == 10);
    T_ASSERT(v.row[6].ft == 24000 && v.row[6].hand && v.row[6].dir == 270 && v.row[6].kt == 200);
    T_ASSERT(v.row[9].ft == 35000 && v.row[9].hand && v.row[9].dir == 0 && v.row[9].kt == 0 && v.row[10].ft == 39000);
    T_ASSERT(v.row[7].dir % 10 == 0 && v.row[7].kt > 0);
    OK(0, "wind real");
    sbx_sim_wind_view(s, "", &v);
    T_ASSERT(v.ground == SBX_BLOW_ESTIMATE && v.nrow == 9 && !v.row[5].hand);
    T_CASE("after `wind none` one thing set is that one, and the rest is calm");
    OK(0, "wind none");
    OK(0, "wind fl300 280/80");
    NEAR(apart(uv_at(s, at, 30000.0), sbx_uv_from(to_true(s, 280), 80.0)), 0.0, 1e-6);
    NEAR(apart(uv_at(s, at, 27000.0), sbx_uv_from(to_true(s, 280), 40.0)), 0.0, 1e-6);
    h.u = h.v = 0.0;
    NEAR(apart(uv_at(s, at, 24000.0), h) + apart(uv_at(s, at, 34000.0), h) + apart(uv_at(s, at, sim_field(s)), h), 0.0, 0.0);
    NO(0, "wind fl300 real", TE(sweatbox_refused_wind_is_off));
    NO(0, "wind EIDW real", TE(sweatbox_refused_wind_is_off));
    OK(0, "wind fl300 off");
    T_ASSERT(!s->st.wind->blows);
    OK(0, "wind EIDW 270/20"); /* that of the circuit too */
    NEAR(apart(uv_at(s, at, sim_field(s) + 1000.0), sbx_uv_from(to_true(s, 270), 20.0)), 0.0, 1e-6);
    NEAR(apart(uv_at(s, at, sim_field(s) + 2000.0), h), 0.0, 1e-6);
    OK(0, "wind real");
    NEAR(apart(uv_at(s, at, 30000.0), uv_at(real, at, 30000.0)), 0.0, 1.0); /* its clock began again */
    sbx_sim_free(s);
    sbx_sim_free(real);
}

/* It stood still for hours, or was saved: it goes on with the wind of now, little by little. */
static void test_long_ago(void)
{
    static const int64_t LATER[] = {4 * HOUR, 5 * HOUR - 150 /* forecasts are for 18:00 */, 50 * HOUR};
    size_t k;
    for (k = 0; k < N_OF(LATER); k++) {
        int64_t now = NOON + HOUR + LATER[k];
        sbx_sim *s = weather_of(37, NOON + HOUR), *t;
        sbx_pt at = play_at(s, play_add(s, "v s p -270 5 2500 C172"))->pos;
        sbx_wind_need n;
        sbx_uv was, first, last;
        double most = 0.0, turned = 0.0;
        char err[200] = "";
        buf x;
        int i;
        T_CASE("paused for hours: nothing is wanted, and it has the wind of then");
        play_run(s, 20);
        OK(0, "wind fl180 100/30");
        was = uv_at(s, at, 30000.0);
        OK(0, "p");
        T_EQ_INT(sbx_sim_wind_need(s, now - 10, &n), 0);
        T_ASSERT(apart(was, uv_at(s, at, 30000.0)) <= 0.0);
        T_CASE("it goes on: with the wind of now, over some minutes, but what was set by hand stays");
        OK(0, "un");
        T_EQ_INT(sbx_sim_wind_need(s, now, &n), 1);
        T_ASSERT(n.at[0] == sbx_wind_step(now) && n.at[1] == sbx_wind_step(now) + 6 * HOUR);
        T_ASSERT(apart(was, uv_at(s, at, 30000.0)) <= 0.0);
        give(s, n.at[0]);
        T_ASSERT(apart(was, uv_at(s, at, 30000.0)) <= 0.0);
        T_EQ_INT(sbx_sim_wind_need(s, now, &n), 1);
        T_ASSERT(n.at[0] == sbx_wind_step(now) + 6 * HOUR && n.at[1] == 0);
        give(s, n.at[0]);
        T_EQ_INT(sbx_wind_time(&s->st.wind->w, s->st.ms), now);
        first = last = uv_at(s, at, 30000.0);
        NEAR(apart(was, first), 0.0, 0.3);
        t = weather_of(38, now); /* one that begins now */
        buf_init(&x, 16u << 20);
        for (i = 1; i <= 900; i++) {
            sbx_uv is;
            s->st.ms += 1000u;
            t->st.ms += 1000u;
            T_EQ_INT(sbx_sim_wind_need(s, now + i, &n), 1);
            for (; n.at[0] != 0; (void)sbx_sim_wind_need(s, now + i, &n))
                give(s, n.at[0]);
            is = uv_at(s, at, 30000.0);
            most = fmax(most, apart(is, last));
            last = is;
            if (i == 100) { /* saved in the middle of it */
                sbx_sim *u = play_start(39);
                T_EQ_INT(sbx_sim_save(s, &x), 0);
                T_EQ_INT(sbx_sim_load(u, buf_slice(&x), err, sizeof err), 0);
                T_ASSERT(same_air(s, u, at, 30000.0));
                u->st.ms += 90000u;
                s->st.ms += 90000u;
                T_ASSERT(same_air(s, u, at, 30000.0));
                s->st.ms -= 90000u;
                sbx_sim_free(u);
            }
            turned = i == 150 ? apart(is, first) : turned;
            if (i > 300)
                NEAR(apart(is, uv_at(t, at, 30000.0)), 0.0, 0.4);
        }
        T_ASSERT(most < 0.02 * apart(first, last) + 0.02 && turned > 0.3 * apart(first, last));
        NEAR(apart(uv_at(s, at, 18000.0), sbx_uv_from(to_true(s, 100), 30.0)), 0.0, 1e-6);
        buf_free(&x);
        sbx_sim_free(s);
        sbx_sim_free(t);
    }
    {
        sbx_sim *s = weather_of(40, NOON + HOUR);
        sbx_wind_need n;
        T_CASE("one of the two forecasts of now cannot be had: the other one does");
        T_EQ_INT(sbx_sim_wind_need(s, NOON + 30 * HOUR, &n), 1);
        give(s, NOON + 30 * HOUR);
        sbx_sim_wind_missing(s);
        T_EQ_INT(sbx_wind_time(&s->st.wind->w, s->st.ms), NOON + 30 * HOUR);
        T_CASE("back in time, before all that: the wind of then, and then again that of now");
        sbx_sim_free(s);
        s = weather_of(41, NOON + HOUR);
        play_run(s, 25);
        OK(0, "p");
        OK(0, "un");
        (void)sbx_sim_wind_need(s, NOON + 30 * HOUR, &n);
        give(s, NOON + 30 * HOUR);
        give(s, NOON + 36 * HOUR);
        play_run(s, 5);
        T_ASSERT(sbx_sim_rewind(s, 20) > 0);
        T_ASSERT(sbx_wind_time(&s->st.wind->w, s->st.ms) < NOON + 2 * HOUR);
        T_EQ_INT(sbx_sim_wind_need(s, NOON + 30 * HOUR + 60, &n), 0);
        OK(0, "un");
        T_EQ_INT(sbx_sim_wind_need(s, NOON + 30 * HOUR + 60, &n), 1);
        T_ASSERT(n.at[0] == 0 || n.at[0] == NOON + 30 * HOUR);
        sbx_sim_free(s);
    }
}

/* A report after another one: the wind turns over some minutes. */
static void test_reports(void)
{
    sbx_sim *s = weather_of(42, NOON + HOUR);
    sbx_wind_need n;
    sbx_wind_view v;
    sbx_uv a, b, is;
    sbx_pt at;
    char icao[] = "EIDW", text[24];
    T_CASE("the next report: what blows turns from the one into the other");
    (void)sbx_sim_wind_need(s, NOON + HOUR, &n);
    at = s->st.wind->w.st[0].pos;
    sbx_sim_wind_report(s, icao, slice_cstr("EIDW 011230Z 24010KT"), NOON + HOUR);
    a = uv_at(s, at, sim_field(s));
    NEAR(apart(a, sbx_uv_from(240.0, 10.0)), 0.0, 1e-6);
    sbx_sim_wind_view(s, "", &v);
    T_ASSERT(v.ground == SBX_BLOW_REPORT);
    T_EQ_INT(v.report, NOON + HOUR / 2);
    sbx_sim_wind_report(s, icao, slice_cstr("EIDW 011300Z 30030G45KT"), NOON + HOUR + 60);
    b = sbx_uv_from(300.0, 30.0);
    NEAR(apart(uv_at(s, at, sim_field(s)), a), 0.0, 1e-6);
    sbx_sim_wind_text(s, "", text, sizeof text); /* what is said is the report */
    T_EQ_STR(text, play_text("%03d/30G45", (int)floor(to_mag(s, 300) / 10.0 + 0.5) * 10));
    s->st.ms += 150000u;
    is = uv_at(s, at, sim_field(s));
    NEAR(is.u, (a.u + b.u) / 2.0, 1e-6);
    NEAR(is.v, (a.v + b.v) / 2.0, 1e-6);
    sbx_sim_wind_report(s, icao, slice_cstr("EIDW 011330Z 30030G45KT"), NOON + 2 * HOUR); /* the same again */
    s->st.ms += 150000u;
    NEAR(apart(uv_at(s, at, sim_field(s)), b), 0.0, 1e-6);
    sbx_sim_free(s);
    T_CASE("when a report was made");
    T_EQ_INT(sbx_wind_metar_time(slice_cstr("EIDW 011230Z 24010KT"), NOON + HOUR), NOON + HOUR / 2);
    T_EQ_INT(sbx_wind_metar_time(slice_cstr("METAR EIDW 312330Z AUTO"), NOON), NOON - 12 * HOUR - HOUR / 2);
    T_EQ_INT(sbx_wind_metar_time(slice_cstr("EIDW 011330Z 24010KT"), NOON + HOUR), NOON + HOUR + HOUR / 2); /* a clock that is slow */
    T_EQ_INT(sbx_wind_metar_time(slice_cstr("EIDW 24010KT"), NOON), NOON);
    T_EQ_INT(sbx_wind_metar_time(slice_cstr("EIDW 321230Z 24010KT"), NOON), NOON);
    T_EQ_INT(sbx_wind_metar_time(slice_cstr("EIDW 012530Z 24010KT"), NOON), NOON);
    T_EQ_INT(sbx_wind_metar_time(slice_cstr("0112"), NOON), NOON);
    T_EQ_INT(sbx_wind_metar_time(slice_cstr("EIDW 291200Z"), 1709208000 + 86400), 1709208000); /* 2024-02-29 */
}

/* The one that flies to another airport wants the weather there once it is near. */
static void test_elsewhere(void)
{
    sbx_apt a;
    sbx_sim *s;
    const sbx_nav *nav = nav_world();
    sbx_wind_need n;
    uint32_t id;
    ac *c;
    T_CASE("the airport where it goes");
    T_EQ_INT(nav_world_apt(&a), 0);
    s = play_start_on(&a, 32);
    sbx_apt_free(&a);
    sbx_sim_set_nav(s, nav, "world");
    sbx_nav_drop(nav);
    sbx_sim_wind_real(s);
    id = play_add(s, "i l j -140 60 9000 B738");
    OK(id, "fp b738 240 xxdb lumix xxdk");
    OK(id, "rte lumix");
    c = sim_get(s, id);
    T_ASSERT(c->plan != NULL && c->plan->there.kind != 0);
    T_EQ_INT(sbx_sim_wind_need(s, NOON, &n), 1);
    T_EQ_INT(n.nstation, 1);
    c->pub.pos = sbx_offset(c->plan->there.pos, 10.0, 30.0);
    T_EQ_INT(sbx_sim_wind_need(s, NOON, &n), 1);
    T_EQ_INT(n.nstation, 2);
    T_EQ_STR(n.station[1], "XXDK");
    OK(0, "wind XXDK 100/20");
    T_ASSERT(play_like(play_said, play_text(TE(sweatbox_answer_wind_by_hand), "XXDK", "100/20")));
    sbx_sim_free(s);
}

static void test_back(void)
{
    sbx_sim *s = play_start(33);
    sbx_air_now was, now;
    sbx_pt at = play_at(s, play_add(s, "v s p -270 5 2500 C172"))->pos;
    T_CASE("back in time: the wind of then");
    OK(0, "wind 270/20");
    play_run(s, 31);
    (void)sbx_sim_wind_at(s, at, 2500, &was);
    OK(0, "wind 90/40");
    play_run(s, 31);
    OK(0, "wind none");
    play_run(s, 5);
    T_ASSERT(sbx_sim_rewind(s, 45) > 0);
    T_ASSERT(sbx_sim_wind_at(s, at, 2500, &now) && memcmp(&was, &now, sizeof was) == 0);
    OK(0, "wind 90/40"); /* what is in the past does not change with it */
    T_ASSERT(sbx_sim_rewind(s, 10) > 0);
    T_ASSERT(sbx_sim_wind_at(s, at, 2500, &now) && memcmp(&was, &now, sizeof was) == 0);
    sbx_sim_free(s);
}

static void test_saved(void)
{
    sbx_sim *s = play_start(34), *t = sbx_sim_new(&s->cfg);
    sbx_pt at = play_at(s, play_add(s, "i l j -270 40 25000 B738"))->pos;
    sbx_wind_need n;
    buf x, y;
    char err[200] = "";
    const char *p;
    size_t bare;
    int i;
    buf_init(&x, 16u << 20);
    buf_init(&y, 16u << 20);
    T_CASE("a session without wind is saved as ever");
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    T_ASSERT(strstr(x.p, "\nwind") == NULL);
    bare = x.len;
    buf_reset(&x);
    T_CASE("saved: by hand and real, and it blows as before");
    sbx_sim_wind_real(s);
    T_EQ_INT(sbx_sim_wind_need(s, NOON + 2 * HOUR, &n), 1);
    give(s, NOON);
    give(s, NOON + 6 * HOUR);
    sbx_sim_wind_report(s, "EIDW", slice_cstr("EIDW 011230Z 24010G22KT 9999"), NOON);
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    T_ASSERT(x.len < bare + 300000u);
    if (sbx_sim_load(t, buf_slice(&x), err, sizeof err) != 0)
        t_fail(__FILE__, __LINE__, "%s", err);
    for (i = 0; i < 60; i++)
        T_ASSERT(same_air(s, t, sbx_offset(at, i * 77.0, i * 5.0), i * 700.0));
    s->st.ms += HOUR * 1000u;
    t->st.ms += HOUR * 1000u;
    T_ASSERT(same_air(s, t, at, 25000.0));
    s->st.ms -= HOUR * 1000u;
    T_EQ_INT(sbx_sim_wind_need(t, NOON + 3 * HOUR, &n), 1);
    T_ASSERT(n.at[0] == NOON && n.at[1] == NOON + 6 * HOUR); /* the rest of the world */
    t->st.ms -= HOUR * 1000u;
    T_EQ_INT(sbx_sim_save(t, &y), 0);
    T_EQ_INT(y.len, x.len);
    T_ASSERT(memcmp(x.p, y.p, x.len) == 0);
    give(t, NOON);
    give(t, NOON + 6 * HOUR);
    T_ASSERT(same_air(s, t, at, 25000.0));
    T_EQ_INT(sbx_sim_wind_need(t, NOON + 2 * HOUR, &n), 1);
    T_ASSERT(n.at[0] == 0 && n.at[1] == 0);
    OK(0, "wind fl200 270/50 fl300 270/80");
    OK(0, "wind 310/12g20");
    OK(0, "wind eidw 300/9");
    buf_reset(&x);
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), 0);
    for (i = 0; i < 60; i++)
        T_ASSERT(same_air(s, t, sbx_offset(at, i * 77.0, i * 5.0), i * 700.0));
    T_CASE("saved: what is damaged is refused, and a file without wind");
    p = strstr(x.p, " is=");
    T_ASSERT(p != NULL);
    x.p[p - x.p + 9] = '*';
    T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), -1);
    T_ASSERT(play_like(err, TE(sweatbox_load_damaged)));
    sbx_sim_free(s);
    s = play_start(35);
    buf_reset(&x);
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), 0);
    T_ASSERT(t->st.wind == NULL);
    T_CASE("one from before there was wind has the real one from now on");
    sbx_sim_free(t);
    s->cfg.real_wind = 1;
    t = sbx_sim_new(&s->cfg);
    T_ASSERT(t->st.wind != NULL && t->st.wind->w.real);
    sbx_sim_wind_source(t, 1);
    T_EQ_INT(play_cmd(t, 0, "wind none"), 0);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), 0);
    T_ASSERT(t->st.wind != NULL && t->st.wind->w.real && t->st.wind->w.t0 == 0 && t->st.wind->w.nst == 0);
    T_EQ_INT(sbx_sim_wind_need(t, NOON + 2 * HOUR, &n), 1);
    T_ASSERT(n.at[0] == NOON && n.at[1] == NOON + 6 * HOUR);
    T_CASE("and one that was calm stays calm");
    T_EQ_INT(play_cmd(t, 0, "wind none"), 0);
    buf_reset(&x);
    T_EQ_INT(sbx_sim_save(t, &x), 0);
    sbx_sim_wind_real(t);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), 0);
    T_ASSERT(t->st.wind != NULL && !t->st.wind->w.real && !t->st.wind->blows);
    sbx_sim_free(s);
    sbx_sim_free(t);
    buf_free(&x);
    buf_free(&y);
}

/* ---- the command -------------------------------------------------------------------------- */

static void blows(const sbx_sim *s, uint32_t id, double dir, double kt)
{
    const sbx_ac *a = play_at(s, id);
    sbx_air_now o;
    double d, k;
    (void)sbx_sim_wind_at(s, a->pos, a->alt_ft, &o);
    sbx_uv_say(o.w, &d, &k);
    NEAR(k, kt, 0.01);
    if (kt > 0.0)
        NEAR(sbx_angle(to_mag(s, d), dir), 0.0, 0.01); /* people say it magnetic, as all directions */
}

static void test_wind(void)
{
    sbx_sim *s = play_start(23);
    uint32_t id = play_add(s, "v s p -270 5 2500 C172"), up = play_add(s, "i l j -90 25 30000 B738");
    sbx_wind_view v;
    ac *c;
    int i;
    T_CASE("wind: none at first");
    SAYS(0, "wind", play_text(TE(sweatbox_answer_wind_calm), "EIDW"));
    SAYS(id, "wind", play_text(TE(sweatbox_answer_wind_aircraft), "2500 ft", "0 kt", 10));
    blows(s, id, 0, 0);
    T_CASE("wind: by hand, for everywhere");
    SAYS(0, "wind 270/15", play_text(TE(sweatbox_answer_wind_by_hand), "EIDW", "270/15"));
    c = sim_get(s, id);
    c->pub.alt_ft = 1200.0;
    blows(s, id, 270, 15);
    blows(s, up, 0, 0); /* the rest stays calm */
    SAYS(id, "wind", play_text(TE(sweatbox_answer_wind_aircraft), "1200 ft", "270/15", 13));
    SAYS(up, "wind", play_text(TE(sweatbox_answer_wind_aircraft), "FL300", "0 kt", -44));
    SAYS(0, "wind 4/8G17", play_text(TE(sweatbox_answer_wind_by_hand), "EIDW", "004/8G17"));
    SAYS(0, "wind 0/10kt", play_text(TE(sweatbox_answer_wind_by_hand), "EIDW", "360/10"));
    SAYS(0, "wind vrb/4", play_text(TE(sweatbox_answer_wind_by_hand), "EIDW", "VRB/4"));
    blows(s, id, 0, 0);
    SAYS(0, "wind 250 at 12 gusting 20", play_text(TE(sweatbox_answer_wind_by_hand), "EIDW", "250/12G20"));
    OK(0, "wind 25012G20KT"); /* a report's is true */
    blows(s, id, to_mag(s, 250), 12);
    T_CASE("wind: for altitudes");
    OK(0, "wind 270/20");
    SAYS(0, "wind 3000 280/30 fl300 290/90", play_text(TE(sweatbox_answer_wind_aloft_by_hand), "3000 ft 280/30, FL300 290/90"));
    T_EQ_INT(play_lines, 2); /* and the ground */
    blows(s, up, 290, 90);
    OK(0, "wind fl 300 300/100");
    blows(s, up, 300, 100);
    OK(0, "wind 300 310/110"); /* a flight level */
    blows(s, up, 310, 110);
    OK(0, "wind fl300 off");
    blows(s, up, 0, 0);
    NO(0, "wind fl300 off", play_text(TE(sweatbox_refused_wind_no_level), "FL300"));
    NO(0, "wind fl240 270/40 fl250", TE(sweatbox_refused_wind)); /* nothing of it is done */
    T_EQ_INT(s->st.wind->w.nlevel, 1);
    for (i = 1; i < (int)SBX_WIND_BY_HAND; i++)
        OK(0, play_text("wind %d 270/40", 10000 + i * 1000));
    NO(0, "wind 9000 270/40", play_text(TE(sweatbox_refused_wind_levels), (int)SBX_WIND_BY_HAND));
    T_CASE("wind: at one airport");
    OK(0, "wind none");
    SAYS(0, "wind eidw 180/7", play_text(TE(sweatbox_answer_wind_by_hand), "EIDW", "180/7"));
    OK(0, "wind 270/20"); /* everywhere: there too */
    SAYS(0, "wind EIDW", play_text(TE(sweatbox_answer_wind_runway_left), "28R", 20, 2)); /* and the runway that it suits best */
    T_EQ_INT(play_lines, 2);
    OK(0, "wind EIDW none");
    SAYS(0, "wind EIDW", play_text(TE(sweatbox_answer_wind_by_hand), "EIDW", "0 kt"));
    OK(0, "wind EIDW off"); /* nothing by hand there any more */
    SAYS(0, "wind EIDW", play_text(TE(sweatbox_answer_wind_calm), "EIDW"));
    OK(0, "wind 120/12");
    SAYS(0, "wind EIDW", play_text(TE(sweatbox_answer_wind_runway_right), "10L", 11, 5));
    NO(0, "wind XXNB 270/10", play_text(TE(sweatbox_refused_wind_airport), "XXNB"));
    T_CASE("wind: what cannot be");
    NO(0, "wind 370/10", play_text(TE(sweatbox_refused_wind_numbers), 99));
    NO(0, "wind 270/100", play_text(TE(sweatbox_refused_wind_numbers), 99));
    NO(0, "wind 270/20g20", play_text(TE(sweatbox_refused_wind_numbers), 99));
    NO(0, "wind fl300 270/251", play_text(TE(sweatbox_refused_wind_numbers), 250));
    NO(0, "wind 270", TE(sweatbox_refused_wind));
    NO(0, "wind 270/", TE(sweatbox_refused_wind));
    NO(0, "wind 270/10x", TE(sweatbox_refused_wind));
    NO(0, "wind 270/10 280/10", TE(sweatbox_refused_wind));
    NO(0, "wind fl300 270/80g90", TE(sweatbox_refused_wind));
    NO(0, "wind fl900 270/80", TE(sweatbox_refused_wind));
    NO(0, "wind much", TE(sweatbox_refused_wind_airport));
    NO(id, "wind 270/10", TE(sweatbox_refused_wind_callsign));
    T_CASE("wind: none, and it can be given later");
    SAYS(0, "wind none", TE(sweatbox_answer_wind_none));
    SAYS(0, "wind", play_text(TE(sweatbox_answer_wind_calm), "EIDW"));
    T_ASSERT(!s->st.wind->blows);
    OK(0, "in 2 wind 100/9");
    play_run(s, 3);
    blows(s, id, 100, 9);
    OK(0, "wind calm");
    blows(s, id, 0, 0);
    T_CASE("wind real: calm as long as there is no weather, and why");
    SAYS(0, "wind real", TE(sweatbox_answer_wind_no_source));
    SAYS(0, "wind", play_text(TE(sweatbox_answer_wind_no_weather), "EIDW"));
    sbx_sim_wind_view(s, "", &v);
    T_ASSERT(v.real && v.lack == SBX_WIND_NO_SOURCE && v.ground == 0 && v.nrow == 9 && v.row[8].kt == 0);
    OK(0, "wind 270/15"); /* by hand it blows all the same */
    T_ASSERT(play_like(play_said, TE(sweatbox_answer_wind_aloft_calm)));
    sbx_sim_wind_source(s, 1);
    SAYS(0, "wind real", TE(sweatbox_answer_wind_real));
    SAYS(0, "wind", play_text(TE(sweatbox_answer_wind_not_yet), "EIDW"));
    sbx_sim_wind_view(s, "", &v);
    T_EQ_INT(v.lack, SBX_WIND_COMING);
    sbx_sim_wind_missing(s);
    SAYS(0, "wind", play_text(TE(sweatbox_answer_wind_lost), "EIDW"));
    sbx_sim_wind_view(s, "", &v);
    T_EQ_INT(v.lack, SBX_WIND_LOST);
    give(s, NOON);
    sbx_sim_wind_view(s, "", &v);
    T_EQ_INT(v.lack, SBX_WIND_THERE);
    sbx_sim_free(s);
}

void suite_sbx_windsim(void)
{
    test_wind();
    test_wants();
    test_rule();
    test_long_ago();
    test_reports();
    test_elsewhere();
    test_back();
    test_saved();
}

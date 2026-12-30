/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What an instructor tells an aircraft that flies a plan (sweatbox/fms.h), and
 * what it then does: altitudes, speeds, arcs, holds, approaches changed late. */
#include <math.h>
#include <string.h>

#include "fms_fly.h"
#include "suites.h"

#define NEAR(got, want, by)                                                                        \
    do {                                                                                           \
        double got_ = (got), want_ = (want), by_ = (by);                                           \
        t_checks++;                                                                                \
        if (!(fabs(got_ - want_) <= by_))                                                          \
            t_fail(__FILE__, __LINE__, "%s: %.3f, not %.3f (within %.3f)", #got, got_, want_, by_); \
    } while (0)

static fms_answer said;
#define DOES(call)                                                                                 \
    do {                                                                                           \
        memset(&said, 0, sizeof said);                                                             \
        t_checks++;                                                                                \
        if ((call) != 0)                                                                           \
            t_fail(__FILE__, __LINE__, "%s: %s", #call, said.err);                                 \
    } while (0)

/* An A320 to the east on a straight way over fixes 30 miles apart: ONE, TWO, THREE, FOUR. */
static sbx_sim *s;
static ac *c;
static flown f;

static sbx_pt along(double nm)
{
    sbx_pt o;
    o.lat = 53.42;
    o.lon = -9.0;
    return sbx_offset(o, 90, nm);
}

static void begin(const char *type, double alt, double kt)
{
    static const char *const NAME[] = {"ONE", "TWO", "THREE", "FOUR"};
    fdraft d;
    int i;
    s = fly_world();
    c = fly_ac(s, type, along(0), alt, 90, kt);
    fdraft_init(&d, NULL);
    for (i = 0; i < 4; i++)
        fly_leg(&d, i > 0 ? SBX_PT_TF : SBX_PT_DF, NAME[i], along(30.0 * (i + 1)));
    fly_plan(s, c, &d);
    flown_begin(&f, s, c->pub.id);
}

static void end(void)
{
    flown_end(&f);
    sbx_sim_free(s);
}

/* What is measured belongs to a plan: from now on to the one it has now. */
static void again(void)
{
    double t = f.t;
    flown_end(&f);
    flown_begin(&f, s, c->pub.id);
    f.t = t;
}

static double nm_past(int fix) { return sbx_dist_nm(along(0), c->pub.pos) - 30.0 * fix; }

static void altitudes(void)
{
    double was, most = 0.0;
    /* cross TWO at 11000, 250 knots or less: it begins down so that it is just there */
    begin("A320", 24000, 300);
    fms_told_altitude(c, 6000);
    c->hold_alt = 24000;
    DOES(fms_cross(s, c, "TWO", 0, SBX_ALT_AT, 11000, SBX_SPD_MOST, 250, &said));
    again();
    flown_until(&f, 50, 0);
    NEAR(c->pub.alt_ft, 24000, 30); /* not yet */
    T_ASSERT(flown_leg_over(&f, 1, 1200));
    NEAR(f.at[1].alt, 11000, 200);
    T_ASSERT(f.at[1].kt < 252.0);
    end();
    /* ten miles before THREE at or above 14000, and up */
    begin("A320", 8000, 280);
    fms_told_altitude(c, 14000);
    c->hold_alt = 14000;
    DOES(fms_cross(s, c, "THREE", 10, SBX_ALT_ABOVE, 14000, SBX_SPD_NONE, 0, &said));
    while (nm_past(3) < -10.0 && f.t < 1500)
        flown_step(&f);
    NEAR(c->pub.alt_ft, 14000, 100);
    end();
    /* what it cannot do it says once */
    begin("A320", 30000, 300);
    c->hold_alt = 5000;
    play_heard[0] = '\0';
    DOES(fms_cross(s, c, "ONE", 0, SBX_ALT_AT, 5000, SBX_SPD_NONE, 0, &said));
    flown_until(&f, 300, 0);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_fmsreport_cannot_cross), "ONE", 5000)));
    T_ASSERT(strstr(play_heard, "\n") == NULL || strstr(strstr(play_heard, "\n") + 1, "ONE") == NULL);
    end();
    /* within 15 miles; at a rate; when it likes */
    begin("A320", 12000, 280);
    DOES(fms_altitude_by(s, c, 8000, NULL, 15, &said));
    while (nm_past(0) < 15.0 && f.t < 1500)
        flown_step(&f);
    NEAR(c->pub.alt_ft, 8000, 150);
    end();
    begin("A320", 30000, 280); /* far too much in one mile: told, and no rate that a saved session does not take */
    DOES(fms_altitude_by(s, c, 2000, NULL, 1, &said));
    T_ASSERT(play_like(said.note, TE(sweatbox_fms_not_in_time)));
    T_ASSERT(c->fms.rate <= 10000.0);
    end();
    begin("A320", 12000, 280);
    c->hold_alt = 6000;
    fms_rate(c, FALT_NORMAL, 800);
    while (f.t < 200) {
        flown_step(&f);
        most = fmax(most, -c->pub.vs_fpm);
    }
    NEAR(most, 800, 15);
    end();
    s = fly_world();
    c = fly_ac(s, "A320", sbx_offset(fly_pt(s, "GERPA").pos, 80, 70), 15000, 260, 300);
    DOES(fms_approach(s, c, "ils28l", "GERPA", 0, &said));
    DOES(fms_direct(s, c, "GERPA", -1, &said));
    DOES(fms_discretion(s, c, 5000, &said));
    flown_begin(&f, s, c->pub.id);
    was = c->pub.alt_ft;
    flown_until(&f, 60, 0);
    NEAR(c->pub.alt_ft, was, 50);
    while (sbx_dist_nm(c->pub.pos, fly_pt(s, "GERPA").pos) > 1.0 && f.t < 1200)
        flown_step(&f);
    NEAR(c->pub.alt_ft, 5000, 200);
    end();
    /* an altitude that was told afterwards counts from then on, whatever was said about fixes before */
    begin("A320", 24000, 300);
    c->hold_alt = 11000;
    DOES(fms_cross(s, c, "THREE", 0, SBX_ALT_AT, 11000, SBX_SPD_NONE, 0, &said));
    flown_until(&f, 60, 0);
    OK(f.id, "cm 22000");
    flown_until(&f, 200, 0);
    NEAR(c->pub.alt_ft, 22000, 50);
    end();
}

static void speeds(void)
{
    double low = 1e9, high = 0.0;
    /* 250 knots below 10000 feet, by itself */
    begin("A320", 14000, 300);
    c->hold_alt = 5000;
    while (f.t < 900) {
        flown_step(&f);
        if (c->pub.alt_ft > 11500.0 && c->pub.alt_ft < 13500.0)
            low = fmin(low, c->pub.ias_kt);
        if (c->pub.alt_ft < 9900.0)
            high = fmax(high, c->pub.ias_kt);
    }
    T_ASSERT(low > 254.0);
    T_ASSERT(high > 200.0 && high < 253.0);
    end();
    /* a speed until a fix, and then its own again */
    begin("A320", 14000, 300);
    DOES(fms_speed(s, c, FSPD_EXACT, 230, "TWO", 0, &said));
    T_ASSERT(flown_leg_over(&f, 0, 900));
    NEAR(c->pub.ias_kt, 230, 3);
    T_ASSERT(flown_leg_over(&f, 1, 900));
    flown_until(&f, 120, 0);
    T_ASSERT(c->pub.ias_kt > 260.0);
    end();
    /* or greater, or less */
    begin("A320", 14000, 250);
    DOES(fms_speed(s, c, FSPD_MOST, 240, NULL, 0, &said));
    flown_until(&f, 200, 0);
    T_ASSERT(c->pub.ias_kt < 242.0);
    DOES(fms_speed(s, c, FSPD_LEAST, 330, NULL, 0, &said));
    flown_until(&f, 200, 0);
    T_ASSERT(c->pub.ias_kt > 328.0);
    DOES(fms_speed(s, c, FSPD_SLOWEST, 0, NULL, 0, &said));
    flown_until(&f, 300, 0);
    T_ASSERT(c->pub.ias_kt < 215.0);
    fms_normal_speed(c);
    flown_until(&f, 200, 0);
    T_ASSERT(c->pub.ias_kt > 260.0);
    end();
    /* a Mach number is a speed that depends on how high it is */
    begin("A320", 35000, 420);
    DOES(fms_mach(s, c, 0.74, &said));
    flown_until(&f, 200, 0);
    NEAR(c->pub.gs_kt, 0.74 * 576.4, 1);
    NEAR(c->pub.ias_kt, 250, 1); /* which is no more than this on its instrument */
    end();
}

static void turned_off(void)
{
    double most = 0.0, hdg;
    sbx_nav_pt q;
    /* an arc to the right around XDB, 12 miles from it, to its radial 180, then the heading it has there */
    s = fly_world();
    q = fly_pt(s, "XDB");
    c = fly_ac(s, "DH8D", sbx_offset(q.pos, 60, 15), 5000, 200, 200);
    DOES(fms_arc(s, c, "XDB", 12, 1, 180, &said));
    flown_begin(&f, s, c->pub.id);
    while (f.t < 1500 && c->nav == NAV_FMS) {
        flown_step(&f);
        if (f.t > 150)
            most = fmax(most, fabs(sbx_dist_nm(q.pos, c->pub.pos) - 12.0));
    }
    T_ASSERT(most < 0.1);
    NEAR(sbx_angle(sbx_bearing(q.pos, c->pub.pos), 177.0), 0, 3);
    end();
    /* after TWO heading 160 until told, and back to THREE */
    begin("A320", 9000, 250);
    DOES(fms_depart(s, c, "TWO", 160, &said));
    again();
    T_ASSERT(flown_leg_over(&f, 1, 900));
    play_heard[0] = '\0';
    flown_until(&f, 700, 0);
    hdg = 160.0 + fms_var(s);
    NEAR(sbx_angle(c->pub.hdg, hdg), 0, 1);
    DOES(fms_rejoin(s, c, "THREE", &said));
    T_ASSERT(flown_leg_over(&f, 3, 1800));
    T_ASSERT(f.at[3].nm < 1.5);
    end();
    /* a hold it leaves by itself when it is time */
    begin("A320", 9000, 230);
    DOES(fms_hold(s, c, "ONE", NULL, &said));
    DOES(fms_hold_until(s, c, s->st.ms + 900000u, &said));
    again();
    flown_until(&f, 890, 0);
    T_EQ_INT(fms_lnav(c), LNAV_HOLD);
    flown_until(&f, 300, 0);
    T_EQ_INT(fms_lnav(c), LNAV_ON);
    T_ASSERT(flown_leg_over(&f, 2, 900));
    end();
    /* a hold where it is */
    begin("A320", 9000, 230);
    flown_until(&f, 60, 0);
    DOES(fms_hold(s, c, NULL, NULL, &said));
    q.pos = c->pub.pos;
    flown_until(&f, 900, 0);
    T_EQ_INT(fms_lnav(c), LNAV_HOLD);
    T_ASSERT(sbx_dist_nm(q.pos, c->pub.pos) < 9.0);
    end();
}

/* On an approach, from the beginning of its way. */
static void on_approach(const char *type, const char *name, const char *from)
{
    s = fly_world();
    c = fly_ac(s, type, along(0), 8000, 270, 200);
    DOES(fms_approach(s, c, name, from, 1, &said));
    DOES(fms_put(s, c, NULL, -1, &said));
    flown_begin(&f, s, c->pub.id);
}

static void lands_on(const char *rw, double secs)
{
    rwview v;
    T_EQ_INT(rw_find(&s->f->g, rw, &v), 0);
    while (f.t < secs && !c->pub.on_ground)
        flown_step(&f);
    T_ASSERT(c->pub.on_ground);
    T_ASSERT(fabs(rw_w(&v, c->p)) < 30.0);
    NEAR(sbx_angle(c->pub.hdg, v.course), 0, 3);
    T_ASSERT(rw_u(&v, c->p) - v.thr > 200.0 && rw_u(&v, c->p) - v.thr < 3500.0);
}

static void late_changes(void)
{
    static const char *const T[] = {"C172", "DH8D", "A320", "B744"};
    size_t i;
    for (i = 0; i < 4; i++) {
        sbx_nav_pt q;
        double low = 1e9;
        /* the runway beside it */
        on_approach(T[i], "ils28l", NULL);
        DOES(fms_sidestep(s, c, "28R", &said));
        lands_on("28R", 3000);
        end();
        /* round to the other end */
        if (i < 3) {
            on_approach(T[i], "ils28l", NULL);
            DOES(fms_circle(s, c, "10R", &said));
            lands_on("10R", 3000);
            end();
        }
        /* cleared straight in: without the procedure turn */
        on_approach(T[i], "ndb28l", "XB");
        c = sim_get(s, f.id);
        end();
        s = fly_world();
        q = fly_pt(s, "XB");
        c = fly_ac(s, T[i], sbx_offset(q.pos, 95, 9), 3000, 275, 160);
        DOES(fms_approach(s, c, "ndb28l", "XB", 1, &said));
        DOES(fms_straight_in(s, c, &said));
        flown_begin(&f, s, c->pub.id);
        lands_on("28L", 800);
        end();
        /* only the localizer: it keeps its altitude until it is cleared */
        s = fly_world();
        q = fly_pt(s, "FF28L");
        c = fly_ac(s, T[i], sbx_offset(q.pos, 105, 8), 2000, 305, 170);
        DOES(fms_localizer(s, c, "28L", &said));
        flown_begin(&f, s, c->pub.id);
        while (sbx_dist_nm(c->pub.pos, q.pos) > 2.5 && f.t < 600)
            flown_step(&f);
        T_EQ_INT(fms_lnav(c), LNAV_ON);
        NEAR(c->pub.alt_ft, 2000, 30);
        DOES(fms_clear_approach(s, c, &said));
        lands_on("28L", 1000);
        end();
        /* told to go around long before the runway: first on to it, not below where it is, then the published way */
        on_approach(T[i], "ils28l", NULL);
        q = fly_pt(s, "FF28L");
        while (c->pub.alt_ft > 1700.0 && f.t < 1500)
            flown_step(&f);
        play_heard[0] = '\0';
        DOES(fms_missed(s, c, &said));
        T_ASSERT(play_was_heard(TE(sweatbox_fmsreport_missed)));
        while (f.t < 3000 && fms_lnav(c) != LNAV_HOLD) {
            flown_step(&f);
            low = fmin(low, c->pub.alt_ft);
        }
        T_EQ_INT(fms_lnav(c), LNAV_HOLD);
        T_ASSERT(low > 1450.0);
        NEAR(c->pub.alt_ft, 4000, 400);
        /* another approach out of that hold */
        DOES(fms_approach(s, c, "rnav28l", NULL, 1, &said));
        lands_on("28L", f.t + 2500);
        end();
        /* the clearance is taken back: it stays as high as it is, on the same way */
        on_approach(T[i], "ils28l", NULL);
        while (c->pub.alt_ft > 2600.0 && f.t < 1500)
            flown_step(&f);
        low = c->pub.alt_ft;
        DOES(fms_cancel_approach(s, c, &said));
        flown_until(&f, 45, 0);
        NEAR(c->pub.alt_ft, low, 250);
        T_EQ_INT(fms_lnav(c), LNAV_ON);
        end();
    }
}

/* Small things that are easily wrong. */
static void small_things(void)
{
    fplan *p;
    buf b;
    char route[200];
    size_t n;
    s = fly_world();
    c = fly_ac(s, "A320", sbx_offset(fly_pt(s, "XDB").pos, 280, 20), 9000, 100, 250);
    memset(&said, 0, sizeof said);
    /* one `then` after the other, also when the first leads back into the plan */
    DOES(fms_route(s, c, "XDB KUGAN BANOR", NULL, NULL, &said));
    DOES(fms_direct(s, c, "CAV", -1, &said));
    DOES(fms_then(s, c, NULL, "KUGAN", &said));
    DOES(fms_then(s, c, NULL, "LUMIX", &said));
    DOES(fms_then(s, c, NULL, "BANOR", &said));
    fms_route_text(c->plan, (size_t)c->fms.leg, route, sizeof route);
    T_EQ_STR(route, "CAV KUGAN LUMIX BANOR");
    /* a hold and a radial, as a route says them */
    DOES(fms_hold(s, c, "KUGAN", NULL, &said));
    fms_route_text(c->plan, (size_t)c->fms.leg, route, sizeof route);
    T_EQ_STR(route, "CAV KUGAN (HOLD) LUMIX BANOR");
    DOES(fms_route(s, c, route, NULL, NULL, &said));
    T_EQ_STR(said.note, "");
    DOES(fms_join(s, c, "XDB", 40, 1, &said));
    fms_route_text(c->plan, (size_t)c->fms.leg, route, sizeof route);
    T_ASSERT(strncmp(route, "XDB R040", 8) == 0);
    /* nothing is in the plan but a hold it has left */
    fms_forget(s, c);
    DOES(fms_hold(s, c, NULL, NULL, &said));
    play_heard[0] = '\0';
    play_run(s, 3);
    T_ASSERT(play_was_heard(TE(sweatbox_fmsreport_holding_here)));
    OK(c->pub.id, "fh 100");
    DOES(fms_leave_hold(s, c, NULL, &said));
    T_ASSERT(c->plan == NULL && c->nav == NAV_HEADING);
    sbx_sim_free(s);
    /* straight to a fix it is over: no circle back to it, but on */
    begin("A320", 9000, 250);
    while (nm_past(1) < 0.6 && f.t < 1500)
        flown_step(&f);
    DOES(fms_direct(s, c, "ONE", -1, &said));
    T_EQ_INT(c->fms.leg, 1);
    flown_until(&f, 60, 0);
    NEAR(sbx_angle(c->pub.hdg, 90), 0, 3);
    end();
    /* what it goes to is known at once, not in the next step */
    begin("A320", 20000, 280);
    DOES(fms_cross(s, c, "TWO", 0, SBX_ALT_AT, 11000, SBX_SPD_NONE, 0, &said));
    NEAR(c->fms.goal, 11000, 1);
    end();
    /* with no path yet, between two steps, it can be saved */
    begin("A320", 9000, 250);
    flown_until(&f, 1, 0);
    n = c->plan->n;
    DOES(fms_join(s, c, "THREE", 90, 0, &said));
    p = c->plan;
    while (c->nav == NAV_HEADING && f.t < 300)
        flown_step(&f);
    T_ASSERT(c->plan == p && p->n == n && c->fms.seg == 0);
    buf_init(&b, 1u << 22);
    T_EQ_INT(sbx_sim_save(s, &b), 0);
    memset(&said, 0, sizeof said);
    T_EQ_INT(sbx_sim_load(s, buf_slice(&b), said.err, sizeof said.err), 0);
    T_EQ_STR(said.err, "");
    buf_free(&b);
    flown_end(&f);
    sbx_sim_free(s);
}

void suite_sbx_fmstell(void)
{
    small_things();
    altitudes();
    speeds();
    turned_off();
    late_changes();
}

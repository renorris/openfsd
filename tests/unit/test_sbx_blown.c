/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Aircraft in the wind (sweatbox/airspeed.c): what a heading, a line, a hold, a circuit, a final and a take-off are in it, compared with
 * the wind triangle and with the same flight in calm air. The checks of sbx_check.h hold after every step. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "fms_fly.h"
#include "nav_world.h"
#include "suites.h"
#include "text/sweatbox.h"

#define NEAR(got, want, by)                                                                        \
    do {                                                                                           \
        double got_ = (got), want_ = (want);                                                       \
        t_checks++;                                                                                \
        if (!(fabs(got_ - want_) <= (by)))                                                         \
            t_fail(__FILE__, __LINE__, "%s: %.3f, not %.3f (within %.3f)", #got, got_, want_, (double)(by)); \
    } while (0)
#define N(a) (sizeof(a) / sizeof((a)[0]))

/* From that true direction, everywhere and at every altitude. */
static void blow(sbx_sim *s, double dir, double kt, double gust)
{
    sbx_sim_wind_everywhere(s, dir, kt);
    s->st.wind->w.all.gust = gust;
}

static sbx_pt here(double brg, double nm)
{
    sbx_pt o;
    o.lat = 53.2;
    o.lon = -4.6;
    return sbx_offset(o, brg, nm);
}

/* Miles right of the line through `at` with that course, and along it. */
static double right_of(sbx_pt at, double crs, sbx_pt q, double *along)
{
    double d = sbx_dist_nm(at, q), a = sbx_angle(crs, sbx_bearing(at, q)) * RAD;
    if (along != NULL)
        *along = d * cos(a);
    return d * sin(a);
}

/* ---- on a heading --------------------------------------------------------------------------- */

/* What is said is an indicated airspeed; what it makes over the ground is another number, also in calm air. */
static void airspeeds(void)
{
    static const struct {
        double alt, kt, gs;
    } AT[] = {{1000, 250, 253.6}, {5000, 250, 268.4}, {10000, 250, 288.7}, {20000, 280, 373.4}, {35000, 270, 457.9}};
    size_t k;
    double down[2] = {0.0, 0.0};
    T_CASE("indicated and true airspeed: the same on the instrument is faster in thin air");
    for (k = 0; k < N(AT); k++) {
        sbx_sim *s = fly_world();
        uint32_t id = play_add(s, play_text("i l j -270 60 %.0f A320", AT[k].alt));
        OK(id, "delete speed restrictions");
        OK(id, play_text("spd %.0f", AT[k].kt));
        play_run(s, 200.0);
        NEAR(play_at(s, id)->ias_kt, AT[k].kt, 1.0);
        NEAR(play_at(s, id)->gs_kt, AT[k].gs, 1.5);
        sbx_sim_free(s);
    }
    {
        sbx_sim *s = fly_world();
        uint32_t id = play_add(s, "i l j -270 60 35000 A320");
        ac hot;
        T_CASE("a Mach number: by the temperature");
        OK(id, "mach .78");
        play_run(s, 200.0);
        NEAR(play_at(s, id)->gs_kt, 0.78 * 576.4, 1.0);
        hot = *sim_get(s, id);
        hot.warm_c = 10.0; /* 10 degrees warmer: faster through the air, the same on the instrument */
        NEAR(air_true(&hot, air_mach_kt(&hot, 0.78)), 0.78 * 576.4 * sqrt((218.8 + 10.0) / 218.8), 1.0);
        NEAR(air_mach_kt(&hot, 0.78), play_at(s, id)->ias_kt, 0.5);
        T_CASE("down at the same angle, high and low");
        OK(id, "spd 280");
        play_run(s, 100.0);
        OK(id, "dm 8000");
        for (k = 0; k < 1500 && play_at(s, id)->alt_ft > 11000.0; k++) {
            const sbx_ac *c = play_at(s, id);
            int i = c->alt_ft > 29000.0 && c->alt_ft < 31000.0 ? 0 : c->alt_ft > 13000.0 && c->alt_ft < 15000.0 ? 1 : -1;
            if (i >= 0)
                down[i] = atan2(0.0 - c->vs_fpm / 60.0, c->gs_kt * KT) / RAD;
            play_run(s, 1.0);
        }
        T_ASSERT(down[0] > 2.0 && down[1] > 2.0);
        NEAR(down[0], down[1], 0.4);
        sbx_sim_free(s);
    }
}

static void triangle(void)
{
    static const double kt[] = {15.0, 60.0, 140.0};
    size_t k;
    int h;
    T_CASE("a heading in a wind: the wind triangle");
    for (k = 0; k < N(kt); k++)
        for (h = 0; h < 360; h += 15) {
            sbx_sim *s = fly_world();
            ac *c;
            sbx_uv w = sbx_uv_from(250.0, kt[k]);
            sbx_pt from;
            double e, n, tas;
            blow(s, 250.0, kt[k], 0.0);
            c = fly_ac(s, "B738", here(0, 0), 9000.0, h, 250.0);
            play_run(s, 20.0);
            from = c->pub.pos;
            tas = air_tas(c);
            e = tas * sin(h * RAD) + w.u;
            n = tas * cos(h * RAD) + w.v;
            play_run(s, 60.0);
            NEAR(c->pub.ias_kt, 250.0, 0.5);
            NEAR(sbx_angle(c->pub.hdg, h), 0.0, 0.1);
            NEAR(c->pub.gs_kt, hypot(e, n), 0.5);
            NEAR(sbx_angle(c->pub.track, atan2(e, n) / RAD), 0.0, 0.3);
            NEAR(sbx_dist_nm(from, c->pub.pos), hypot(e, n) / 60.0, 0.02);
            NEAR(sbx_angle(sbx_bearing(from, c->pub.pos), atan2(e, n) / RAD), 0.0, 0.3);
            sbx_sim_free(s);
        }
}

/* Another session beside the one that is checked at every step. */
static void run_beside(sbx_sim *s, double secs)
{
    int i;
    for (i = 0; i < (int)(secs * 5.0 + 0.5); i++)
        sbx_sim_step(s);
}

/* Whatever it is told on vectors: it flies as in calm air, and the air takes it along. */
static void vectors(void)
{
    static const char *const told[] = {"fh 040", "spd 210", "cm 6000", "tr 270", "tl 100", "cm 11000", "fph", "spd 250"};
    static const char *const as[] = {"i l j", "v s p", "i l t"}, *const type[] = {"B738", "C172", "DH8D"};
    size_t k;
    T_CASE("vectors: as in calm air, and it drifts with the air");
    for (k = 0; k < N(as); k++) {
        sbx_sim *calm = play_start(40 + k), *s = play_start(40 + k);
        uint32_t a, b;
        double secs = 0.0;
        size_t i;
        sbx_uv w = sbx_uv_from(300.0, 35.0);
        sbx_pt from;
        char line[80];
        snprintf(line, sizeof line, "%s -120 25 5000 %s", as[k], type[k]);
        blow(s, 300.0, 35.0, 0.0);
        a = play_add(calm, line);
        b = play_add(s, line);
        for (i = 0; i < N(told); i++) {
            if (k == 1 && (i == 1 || i == 5 || i == 7))
                continue;
            t_checks += 2;
            if (play_cmd(calm, a, told[i]) != 0 || play_cmd(s, b, told[i]) != 0)
                t_fail(__FILE__, __LINE__, "%s: %s", told[i], play_said);
            run_beside(calm, 50.0);
            play_run(s, 50.0);
            secs += 50.0;
            from = play_at(calm, a)->pos;
            NEAR(sbx_angle(play_at(calm, a)->hdg, play_at(s, b)->hdg), 0.0, 0.5);
            NEAR(play_at(calm, a)->alt_ft, play_at(s, b)->alt_ft, 1.0);
            NEAR(play_at(calm, a)->bank, play_at(s, b)->bank, 0.5);
            NEAR(sbx_dist_nm(from, play_at(s, b)->pos), 35.0 * secs / 3600.0, 0.03 + 0.0002 * secs);
            NEAR(sbx_angle(sbx_bearing(from, play_at(s, b)->pos), atan2(w.u, w.v) / RAD), 0.0, 3.0);
        }
        sbx_sim_free(calm);
        sbx_sim_free(s);
    }
}

/* ---- on a way ---------------------------------------------------------------------------------- */

static void routes(void)
{
    static const struct {
        const char *type;
        double alt, kt, wind, turn;  /* turn: miles that it may need for one at a fix */
    } v[] = {{"C172", 3000, 105, 0, 3}, {"B738", 9000, 250, 0, 6}, {"B738", 9000, 250, 60, 7}, {"B744", 33000, 250, 130, 18}, {"DH8D", 7000, 230, 45, 7}, {"C172", 3000, 105, 30, 3}};
    static const double turn[] = {0, 25, -60, 90, -80, 70, -20, 45};
    size_t k, i;
    int from;
    T_CASE("a route: its lines stay lines, with a crab");
    for (k = 0; k < N(v); k++)
        for (from = 10; from < 360; from += 45) {
            sbx_sim *s = fly_world();
            ac *c;
            fdraft d;
            flown f;
            sbx_pt at = here(0, 0);
            double crs = 80.0, most = 0.0;
            blow(s, from, v[k].wind, 0.0);
            c = fly_ac(s, v[k].type, here(260, 8), v[k].alt, 80, v[k].kt);
            fdraft_init(&d, NULL);
            for (i = 0; i < N(turn); i++) {
                char name[8];
                crs = sbx_norm360(crs + turn[i]);
                snprintf(name, sizeof name, "WAY%u", (unsigned)i);
                fly_leg(&d, i == 0 ? SBX_PT_DF : SBX_PT_TF, name, at);
                at = sbx_offset(at, crs, 12.0 + 2.0 * v[k].turn);
            }
            fly_plan(s, c, &d);
            flown_begin(&f, s, c->pub.id);
            while (c->nav == NAV_FMS && f.t < 7200.0 && f.leg < (int)N(turn) - 1) {
                double off, u;
                flown_step(&f);
                if (f.leg > 0 && f.leg < (int)c->plan->n && fabs(c->pub.bank) < 1.0 && c->fms.over_ft <= 0.0) {
                    const fleg *l = &c->plan->v[f.leg], *b = l - 1;
                    double hdg, gs;
                    off = right_of(l->fix.pos, sbx_bearing(l->fix.pos, b->fix.pos) + 180.0, c->pub.pos, &u);
                    if (u < -v[k].turn && u > v[k].turn + 3.0 - sbx_dist_nm(b->fix.pos, l->fix.pos)) {
                        most = fmax(most, fabs(off));
                        (void)sbx_wind_crab(sbx_uv_from(from, v[k].wind), c->pub.track, air_tas(c), &hdg, &gs);
                        t_checks++;
                        if (fabs(gs - c->pub.gs_kt) > 1.0 || fabs(sbx_angle(hdg, c->pub.hdg)) > 1.0)
                            t_fail(__FILE__, __LINE__, "%s, %d/%.0f, on a track of %.0f: %.0f kt, heading %.0f, not %.0f kt, heading %.0f", v[k].type, from, v[k].wind, c->pub.track, c->pub.gs_kt, c->pub.hdg, gs, hdg);
                    }
                }
            }
            t_checks++;
            if (f.leg != (int)N(turn) - 1)
                t_fail(__FILE__, __LINE__, "%s, %d/%.0f: only as far as leg %d after %.0f s", v[k].type, from, v[k].wind, f.leg, f.t);
            t_checks++;
            if (most > 0.1)
                t_fail(__FILE__, __LINE__, "%s, %d/%.0f: %.2f NM beside its line", v[k].type, from, v[k].wind, most);
            for (i = 0; i < 400; i++) /* past the last corner */
                flown_step(&f);
            flown_judge(&f, play_text("%s in %d/%.0f", v[k].type, from, v[k].wind));
            flown_end(&f);
            sbx_sim_free(s);
        }
}

/* Light on the ground, strong above. */
static void weather(sbx_sim *s)
{
    sbx_wind *w;
    blow(s, 200.0, 12.0, 0.0);
    w = wind_edit(s);
    (void)sbx_wind_level_set(w, 4000.0, sbx_uv_from(220.0, 30.0));
    (void)sbx_wind_level_set(w, 12000.0, sbx_uv_from(240.0, 45.0));
    (void)sbx_wind_level_set(w, 30000.0, sbx_uv_from(260.0, 90.0));
    wind_edited(s);
}

/* Every procedure that is published, within the limits of calm air. */
static void published(void)
{
    T_CASE("every published procedure, in the wind");
    fly_weather = weather;
    fly_published();
    fly_weather = NULL;
}

/* The inbound leg takes the time that it should, from wherever the wind blows. */
static void holds(void)
{
    static const struct {
        const char *type;
        double alt, kt, wind, minutes;
    } v[] = {{"A320", 6000, 210, 40, 1.0}, {"DH8D", 9000, 190, 40, 1.0}, {"B738", 18000, 240, 70, 1.5}, {"C172", 3000, 95, 0, 1.0}, {"C172", 3000, 95, 25, 1.0}};
    size_t k;
    int from, left;
    T_CASE("a hold: the inbound leg takes a minute, or one and a half high up, and it stays on it");
    for (k = 0; k < N(v); k++)
        for (from = 0; from < 360; from += 45) {
            sbx_sim *s = fly_world();
            ac *c;
            fdraft d;
            flown f;
            fms_holding h;
            fms_answer a;
            sbx_pt fix = here(0, 0);
            double in, side, u, w, straight = 0.0, wrong = 0.0, beside = 0.0;
            int rounds = 0;
            left = (from / 45) % 2;
            side = left ? -1.0 : 1.0;
            memset(&a, 0, sizeof a);
            blow(s, from, v[k].wind, 0.0);
            c = fly_ac(s, v[k].type, here(200, 10), v[k].alt, 20, v[k].kt);
            fdraft_init(&d, NULL);
            fly_leg(&d, SBX_PT_DF, "HOLDN", fix);
            fly_plan(s, c, &d);
            h.inbound = 100;
            h.turn = left ? -1 : 1;
            h.minutes = v[k].minutes;
            h.nm = 0.0;
            T_EQ_INT(fms_hold(s, c, "HOLDN", &h, &a), 0);
            c->fms.spd_kind = 0;
            c->hold_kt = v[k].kt;
            in = (double)c->plan->v[1].crs_true;
            flown_begin(&f, s, c->pub.id);
            while (c->fms.hold_n < 5 && f.t < 3600.0) {
                int was = c->fms.hold_n;
                flown_step(&f);
                w = right_of(fix, in, c->pub.pos, &u) * side;
                if (c->fms.hold_n != was) {
                    T_ASSERT(sbx_dist_nm(fix, c->pub.pos) < 0.1);
                    if (c->fms.hold_n > 2) {
                        rounds++;
                        t_checks++;
                        if (fabs(straight - v[k].minutes * 60.0) > (v[k].kt < 100.0 ? 11.0 : 6.0) * v[k].minutes)
                            t_fail(__FILE__, __LINE__, "%s in %d/%.0f, inbound %.0f: %.0f s inbound", v[k].type, from, v[k].wind, in, straight);
                    }
                    straight = 0.0;
                }
                if (c->fms.hold_n >= 2) {
                    wrong = fmin(wrong, w);
                    if (fabs(w) < 0.1 && fabs(sbx_angle(in, c->pub.track)) < 6.0 && fabs(c->pub.bank) < 5.0) {
                        straight += DT;
                        if (straight > 25.0)
                            beside = fmax(beside, fabs(w));
                    }
                }
            }
            T_EQ_INT(rounds, 3);
            t_checks++;
            if (wrong < -0.2 || beside > 0.05)
                t_fail(__FILE__, __LINE__, "%s in %d/%.0f: %.2f NM on the wrong side, %.2f beside the inbound leg", v[k].type, from, v[k].wind, -wrong, beside);
            flown_end(&f);
            sbx_sim_free(s);
        }
}

/* The most miles between a place and the line that is shown. */
static double beside_line(const sbx_fms *o, sbx_pt q)
{
    double best = 1e9;
    size_t i;
    for (i = 0; i + 1u < o->npt; i++) {
        double len = sbx_dist_nm(o->pt[i], o->pt[i + 1u]), u, w;
        if (len < 1e-4)
            continue;
        w = right_of(o->pt[i], sbx_bearing(o->pt[i], o->pt[i + 1u]), q, &u);
        best = fmin(best, u < 0.0 || u > len ? fmin(sbx_dist_nm(o->pt[i], q), sbx_dist_nm(o->pt[i + 1u], q)) : fabs(w));
    }
    return best;
}

/* The first time round a hold, each step of it. w: miles into the side of the hold; trk: degrees from the inbound course, positive the
 * way of the hold's turns; bank likewise. */
typedef struct {
    struct {
        double w, trk, bank;
    } v[6000];
    int n;
    double shown;            /* the most miles beside the line that was shown a minute before the fix */
} entered;

/* How long it flew out on that course (as trk), in seconds, from the middle of rolling out of one turn to the middle of rolling into the
 * next: there it has half of the bank that it had, or has, 5 degrees of its way later. *back: where the turn back begins; -1: never. */
static double minute_of(const entered *e, double out, int *back)
{
    int a = 0, z;
    double bank;
    *back = -1;
    while (a < e->n && !(fabs(e->v[a].bank) < 3.0 && fabs(sbx_angle(out, e->v[a].trk)) < 2.5))
        a++;
    for (z = a; z < e->n && fabs(sbx_angle(out, e->v[z].trk)) < 5.0; z++)
        ;
    if (z >= e->n)
        return 0.0;
    for (bank = fabs(e->v[z].bank); fabs(e->v[z].bank) > bank / 2.0; z--)
        ;
    while (a > 0 && fabs(sbx_angle(out, e->v[a].trk)) < 5.0)
        a--;
    for (bank = fabs(e->v[a].bank); a < z && a > 0 && fabs(e->v[a].bank) > bank / 2.0; a++)
        ;
    *back = z;
    return (z - a) * DT;
}

/* The FAA's entries (AIM 5-3-8 and its figure): a minute out, beside the course on the other side of it, or 30 degrees into the hold.
 * Then one turn, the way of the hold, through more than half a circle, onto the course or to the fix. */
static void entries(void)
{
    static const struct {
        const char *type;
        double alt, kt, leg_s;
        int fits;            /* in calm air there is room for the course before the fix, from everywhere but -175 */
    } v[] = {{"A320", 9000, 230, 60, 1}, {"A320", 14000, 230, 60, 1}, {"B738", 18000, 265, 90, 0}, {"B738", 24000, 265, 90, 0}, {"C172", 4000, 100, 60, 1}};
    static const double wind[] = {-1, 0, 90, 180, 270}; /* calm, else 40 kt from there against the inbound course */
    static const double comes[] = {118, 135, 150, 170, -78, -100, -140, -175}; /* its course over the fix, likewise: from 110 on a teardrop */
    static entered e;
    static sbx_fms line;
    size_t k, b, i;
    int left;
    T_CASE("a hold's teardrop and parallel entries: a minute out, whatever the speed, the height and the wind");
    for (k = 0; k < N(v); k++)
        for (b = 0; b < N(wind); b++)
            for (i = 0; i < N(comes); i++)
                for (left = 0; left < 2; left++) {
                    const double side = left ? -1.0 : 1.0, in = 100.0, crs = sbx_norm360(in + side * comes[i]);
                    const int tear = comes[i] > 0.0, dir = tear ? 1 : -1; /* the turn back, as if the hold turned right */
                    const double out = tear ? 150.0 : 180.0;
                    sbx_sim *s = fly_world();
                    ac *c;
                    fdraft d;
                    flown f;
                    fleg *l;
                    const sbx_pt fix = here(0, 0);
                    double secs, r, u, w, sum = 0.0, turned = 0.0, over, far_side = 0.0, straight = 0.0, wrong = 0.0;
                    int q, back, inside = 0;
                    char what[120];
                    snprintf(what, sizeof what, "%s at %.0f, wind %.0f, %s turns, over the fix at %.0f", v[k].type, v[k].alt, wind[b], left ? "left" : "right", comes[i]);
                    if (wind[b] >= 0.0)
                        blow(s, sbx_norm360(in + wind[b]), 40.0, 0.0);
                    c = fly_ac(s, v[k].type, here(crs + 180.0, 25), v[k].alt, crs, v[k].kt);
                    fdraft_init(&d, NULL);
                    fly_leg(&d, SBX_PT_DF, "HOLDN", fix);
                    l = fly_course(&d, SBX_PT_HM, "HOLDN", fix, in);
                    l->d.turn = left ? 'L' : 'R';
                    l->d.dist = -1.0f;
                    fly_plan(s, c, &d);
                    flown_begin(&f, s, c->pub.id);
                    line.npt = 0;
                    e.n = 0;
                    e.shown = 0.0;
                    while (c->fms.hold_n < 2 && f.t < 3600.0 && e.n < (int)N(e.v)) {
                        flown_step(&f);
                        if (c->fms.hold_n == 0 && line.npt == 0 && sbx_dist_nm(c->pub.pos, fix) < c->pub.gs_kt / 60.0)
                            (void)sbx_sim_fms(s, f.id, &line);
                        if (c->fms.hold_n == 1) {
                            e.v[e.n].w = right_of(fix, in, c->pub.pos, &u) * side;
                            e.v[e.n].trk = sbx_angle(in, c->pub.track) * side;
                            e.v[e.n++].bank = c->pub.bank * side;
                            e.shown = fmax(e.shown, beside_line(&line, c->pub.pos));
                        }
                    }
                    secs = minute_of(&e, out, &back);
                    t_checks++;
                    if (back < 0) {
                        t_fail(__FILE__, __LINE__, "%s: it does not come back", what);
                        flown_end(&f);
                        sbx_sim_free(s);
                        continue;
                    }
                    for (q = 0; q < e.n; q++) {
                        if (q < back) /* out: on its own side of the course */
                            far_side = fmin(far_side, e.v[q].w * dir);
                        else if (dir < 0) { /* back from beside it: into the hold, and not across the course again */
                            inside |= e.v[q].w > 0.1;
                            if (inside)
                                far_side = fmin(far_side, e.v[q].w);
                        }
                        if (q > back) {
                            sum += sbx_angle(e.v[q - 1].trk, e.v[q].trk) * dir;
                            turned = fmax(turned, sum);
                        }
                    }
                    over = e.v[e.n - 1].trk;
                    /* with a turn out of 5 degrees the seconds of that turn are in it */
                    t_checks++;
                    if (fabs(secs - (comes[i] < -170.0 ? 63.0 : 60.0)) > (comes[i] < -170.0 ? 4.0 : 2.0))
                        t_fail(__FILE__, __LINE__, "%s: %.1f s out", what, secs);
                    t_checks++;
                    if (turned < 179.0 || far_side < -0.05 || (!tear && !inside))
                        t_fail(__FILE__, __LINE__, "%s: %.0f degrees back, %.2f NM on the wrong side", what, turned, far_side);
                    t_checks++;
                    if (sbx_dist_nm(fix, c->pub.pos) > 0.08 || e.shown > 0.1)
                        t_fail(__FILE__, __LINE__, "%s: %.2f NM from the fix, %.2f beside what was shown", what, sbx_dist_nm(fix, c->pub.pos), e.shown);
                    t_checks++; /* on the course, or right to the fix: from the side that the turn ended on */
                    if (fabs(over) > 3.0 && (over * dir < 0.0 || fabs(over) > 100.0 || (wind[b] < 0.0 && v[k].fits && comes[i] > -170.0)))
                        t_fail(__FILE__, __LINE__, "%s: back over the fix at %.0f", what, over);
                    /* a turn that swings through the course needs that much room beside it: the circle of its bank, with all of the wind behind it,
                     * and a tenth more to roll into it */
                    u = (air_tas(c) + (wind[b] >= 0.0 ? 40.0 : 0.0)) * KT;
                    r = fmax(u * u / (G_FT * tan(25.0 * RAD)), u * u / (air_tas(c) * KT * 3.0 * RAD)) / 0.9 / NM_FT;
                    for (q = back; q < e.n; q++) {
                        t_checks++;
                        if (tear && e.v[q].w < e.v[back].w - (1.1 + cos(30.0 * RAD)) * r - 0.3) {
                            t_fail(__FILE__, __LINE__, "%s: %.2f NM beyond the course", what, -e.v[q].w);
                            break;
                        }
                    }
                    /* and then it holds: the way in is right from the first way out after the entry on */
                    while (c->fms.hold_n < 4 && f.t < 5400.0) {
                        int was = c->fms.hold_n;
                        flown_step(&f);
                        w = right_of(fix, in, c->pub.pos, &u) * side;
                        if (c->fms.hold_n != was) {
                            t_checks++;
                            if (fabs(straight - v[k].leg_s) > 6.0 || wrong < -0.2 || fabs(sbx_angle(in, c->pub.track)) > 2.0)
                                t_fail(__FILE__, __LINE__, "%s: round %d, %.0f s in, %.2f NM on the wrong side", what, was, straight, -wrong);
                            straight = wrong = 0.0;
                        } else if (u < 0.0 && fabs(sbx_angle(in, c->pub.track)) < 90.0)
                            wrong = fmin(wrong, w);
                        if (fabs(w) < 0.03 && fabs(sbx_angle(in, c->pub.track)) < 1.0)
                            straight += DT;
                    }
                    T_EQ_INT(c->fms.hold_n, 4);
                    if (getenv("ENTRIES_SAY") != NULL)
                        printf("ENTRY %s: %.1f s, turns %.0f, over %.0f, shown %.3f\n", what, secs, turned, over, e.shown);
                    flown_end(&f);
                    sbx_sim_free(s);
                }
}

/* Cleared for the ILS on a heading of 30 degrees to it, with the wind across. */
/* A session that was loaded has to be given its navigation data again. */
static void give_nav(sbx_sim *s)
{
    const sbx_nav *n = nav_world();
    sbx_sim_set_nav(s, n, "world.nav");
    sbx_nav_drop(n);
}

typedef struct {
    int n;
} rounds;

static void on_rounds(void *ud, int kind, uint32_t id, uint32_t khz, const char *text)
{
    (void)id;
    (void)khz;
    ((rounds *)ud)->n += kind == SBX_SAY_REPORT && play_like(text, TE(sweatbox_fmsreport_once_more));
}

/* An approach that begins with a hold: once round, and once more only if that did not lead onto the course. */
static void begins_with_a_hold(void)
{
    static const struct {
        const char *type;
        double alt, kt;
    } v[] = {{"C172", 3000, 100}, {"A320", 4000, 200}, {"B738", 5000, 200}, {"B744", 6000, 200}};
    static const double comes[] = {0, 60, 118, 150, 175, -60, -78, -100, -140, -175};
    static const double wind[] = {-1, 0, 90, 180, 270}; /* calm, else 30 kt from there against the inbound course */
    size_t k, b, i;
    int left, more = 0, all = 0;
    T_CASE("an approach that begins with a hold goes on when the aircraft is on the course");
    for (k = 0; k < N(v); k++)
        for (b = 0; b < N(wind); b++)
            for (i = 0; i < N(comes); i++)
                for (left = 0; left < 2; left++) {
                    const double side = left ? -1.0 : 1.0, in = 100.0, crs = sbx_norm360(in + side * comes[i]);
                    const sbx_pt fix = here(0, 0);
                    sbx_sim *s = fly_world();
                    rounds said = {0};
                    fdraft d;
                    flown f;
                    fleg *l;
                    ac *c;
                    double off = 0.0, u;
                    int n = 0;
                    s->cfg.say = on_rounds;
                    s->cfg.ud = &said;
                    if (wind[b] >= 0.0)
                        blow(s, sbx_norm360(in + wind[b]), 30.0, 0.0);
                    c = fly_ac(s, v[k].type, here(crs + 180.0, 15), v[k].alt, crs, v[k].kt);
                    fdraft_init(&d, NULL);
                    fly_leg(&d, SBX_PT_DF, "HOLDN", fix);
                    l = fly_course(&d, SBX_PT_HF, "HOLDN", fix, in);
                    l->d.turn = left ? 'L' : 'R';
                    l->d.dist = -1.0f;
                    fly_leg(&d, SBX_PT_TF, "FINAL", here(in, 8));
                    fly_plan(s, c, &d);
                    flown_begin(&f, s, c->pub.id);
                    while (c->fms.leg < 2 && f.t < 3000.0) {
                        off = c->pub.track;
                        n = c->fms.hold_n;
                        flown_step(&f);
                    }
                    all++;
                    more += n == 2;
                    t_checks++;
                    if (c->fms.leg != 2 || n < 1 || n > 2 || said.n != n - 1 || fabs(sbx_angle(in, off)) > HOLD_OFF_DEG + 3.0 || (n == 2 && fabs(sbx_angle(in, off)) > 3.0))
                        t_fail(__FILE__, __LINE__, "%s over the fix at %.0f, wind %.0f, %s turns: leg %d after %d rounds, said %d times, %.0f degrees off", v[k].type,
                               comes[i], wind[b], left ? "left" : "right", c->fms.leg, n, said.n, sbx_angle(in, off));
                    while (sbx_dist_nm(fix, c->pub.pos) < 3.0 && f.t < 3300.0)
                        flown_step(&f);
                    t_checks++;
                    if (fabs(right_of(fix, in, c->pub.pos, &u)) > 0.1 && fabs(comes[i]) < 170.0 && n == 2)
                        t_fail(__FILE__, __LINE__, "%s at %.0f, wind %.0f: %.2f NM beside the course, 3 NM behind the fix", v[k].type, comes[i], wind[b],
                               right_of(fix, in, c->pub.pos, &u));
                    flown_end(&f);
                    sbx_sim_free(s);
                }
    if (getenv("ENTRIES_SAY") != NULL)
        printf("once more: %d of %d\n", more, all);
    T_ASSERT(more > 0 && more < all / 2);
}

static void intercepts(void)
{
    static const char *const hdg[] = {"250", "310"};
    size_t k, i;
    T_CASE("onto a localizer from a heading, with the wind across");
    for (k = 0; k < 2; k++)
        for (i = 0; i < 2; i++) {
            sbx_sim *s = fly_world();
            rwview rv;
            uint32_t id;
            double over = 0.0, most = 0.0;
            int on = 0, j;
            T_ASSERT(rw_find(&s->f->g, "28L", &rv) == 0);
            blow(s, sbx_norm360(rv.course + (i == 0 ? 90.0 : -90.0)), 30.0, 0.0);
            id = play_add(s, k == 0 ? "i l j -75 20 3000 B738" : "i l j -118 20 3000 B738");
            OK(id, play_text("fh %s", hdg[k]));
            OK(id, "app ils28l");
            for (j = 0; j < 3000 && !play_at(s, id)->on_ground; j++) {
                const ac *c = sim_get(s, id);
                double x = rw_w(&rv, c->p) / NM_FT;
                play_step(s);
                if (fabs(x) < 0.02)
                    on = 1;
                if (on && rw_u(&rv, c->p) < rv.thr - 3.0 * NM_FT)
                    over = fmax(over, fabs(x));
                if (rw_u(&rv, c->p) > rv.thr - 4.0 * NM_FT)
                    most = fmax(most, fabs(x));
            }
            t_checks++;
            if (!on || over > 0.2 || most > 0.03 || !play_at(s, id)->on_ground)
                t_fail(__FILE__, __LINE__, "heading %s, wind from the %s: on it %d, then %.2f NM beside it, and %.3f on final; %s", hdg[k], i == 0 ? "right" : "left", on, over, most, play_at(s, id)->status);
            sbx_sim_free(s);
        }
}

/* Down in time with a lot of wind behind or ahead. */
static void descents(void)
{
    static const double from[] = {0.0, 280.0, 100.0}, kt[] = {0.0, 80.0, 80.0};
    double begins[3] = {0};
    size_t k;
    T_CASE("down in time for a fix, with the wind behind and ahead");
    for (k = 0; k < 3; k++) {
        sbx_sim *s = fly_world();
        uint32_t id = play_add(s, "i l j -278 150 30000 B738");
        sbx_pt xdb = fly_pt(s, "XDB").pos;
        double nm = 1e9;
        blow(s, from[k], kt[k], 0.0);
        OK(id, "dct xdb");
        OK(id, "cross xdb at 11000");
        play_heard[0] = '\0';
        while (sbx_dist_nm(play_at(s, id)->pos, xdb) < nm) {
            nm = sbx_dist_nm(play_at(s, id)->pos, xdb);
            if (begins[k] <= 0.0 && play_at(s, id)->alt_ft < 29700.0)
                begins[k] = nm;
            play_run(s, 1.0);
        }
        T_ASSERT(nm < 1.0);
        NEAR(play_at(s, id)->alt_ft, 11000.0, 150.0);
        T_ASSERT(!play_was_heard(play_text(TE(sweatbox_fmsreport_cannot_cross), "XDB", 11000)));
        sbx_sim_free(s);
    }
    t_checks++;
    if (!(begins[1] > begins[0] + 10.0 && begins[2] < begins[0] - 5.0))
        t_fail(__FILE__, __LINE__, "it goes down %.0f NM before with the wind behind, %.0f in calm air, %.0f against it", begins[1], begins[0], begins[2]);
}

/* ---- on and around a runway ---------------------------------------------------------------------- */

typedef struct {
    double downwind, off;    /* the farthest from the runway on downwind, in feet, and how far that changes on it */
    double beyond;           /* before the threshold */
    double touch, nose, jump;/* where it touches down beside the centre line, how its nose stands, and the most that turns in a step on the way there */
    double climb;            /* the most beside the runway's line on the first mile after it has lifted off */
    int around;
} round_;

/* A touch-and-go after two miles of final, once around, and to a stop. */
static round_ circuit(const char *runway, const char *what, const char *turn, double from, double kt, double gust)
{
    sbx_sim *s = play_start(77);
    rwview rv;
    uint32_t id;
    round_ r;
    double low = 1e9, high = 0.0, was, up = -1.0;
    int i, landed = 0;
    memset(&r, 0, sizeof r);
    blow(s, from, kt, gust);
    play_heard[0] = '\0';
    T_ASSERT(rw_find(&s->f->g, runway, &rv) == 0);
    id = play_add(s, play_text("%s %s 3 %s", what[0] == 'B' || what[0] == 'A' ? "v l j" : "v s p", runway, what));
    OK(id, turn);
    OK(id, "tg");
    was = play_at(s, id)->hdg;
    for (i = 0; i < 9000; i++) {
        const ac *c = sim_get(s, id);
        double u, w;
        int ground = c->pub.on_ground;
        if (landed == 1 && c->pub.st == SBX_ST_DOWNWIND && c->pub.landing != SBX_LAND_FULL_STOP)
            OK(id, "fs");
        play_step(s);
        c = sim_get(s, id);
        u = rw_u(&rv, c->p);
        w = rw_w(&rv, c->p);
        if (fabs(w) < 400.0 && c->pub.alt_ft < sim_field(s) + 100.0)
            r.jump = fmax(r.jump, fabs(sbx_angle(was, c->pub.hdg)));
        was = c->pub.hdg;
        if (c->pub.on_ground && !ground) {
            r.touch = fmax(r.touch, fabs(w));
            r.nose = fmax(r.nose, fabs(sbx_angle(rv.course, c->pub.hdg)));
            up = -1.0;
            if (++landed == 2)
                break;
        }
        if (!c->pub.on_ground && ground)
            up = u;
        if (up >= 0.0 && c->pub.st == SBX_ST_UPWIND && u < up + NM_FT)
            r.climb = fmax(r.climb, fabs(w));
        if (landed == 1 && c->pub.st == SBX_ST_DOWNWIND && !c->turning && u > rv.thr && u < rv.len) {
            low = fmin(low, fabs(w));
            high = fmax(high, fabs(w));
        }
        if (landed == 1 && !c->pub.on_ground)
            r.beyond = fmax(r.beyond, rv.thr - u);
    }
    r.downwind = high;
    r.off = high - low;
    r.around = play_was_heard(play_text(TE(sweatbox_report_around_wind)));
    t_checks++;
    if (landed != 2)
        t_fail(__FILE__, __LINE__, "%s, %s, %.0f/%.0f: it has landed %d times and is %s; %s", runway, what, from, kt, landed, play_at(s, id)->status, play_heard);
    sbx_sim_free(s);
    return r;
}

static void circuits(void)
{
    static const char *const what[] = {"C172", "BE58", "B738"};
    size_t k;
    int from, left;
    T_CASE("circuits keep their shape, and landings are on the centre line");
    for (k = 0; k < N(what); k++)
        for (left = 0; left < 2; left++) {
            const char *turn = left ? "mlt" : "mrt";
            round_ calm = circuit("28L", what[k], turn, 0.0, 0.0, 0.0);
            for (from = 5; from < 360; from += 45) {
                double kt = k == 2 ? 30.0 : 15.0, a = (from - 275.0) * RAD;
                round_ r;
                if (kt * cos(a) < -14.0 || (k < 2 && fabs(kt * sin(a)) > 14.9))
                    continue; /* nobody lands there then */
                r = circuit("28L", what[k], turn, from, kt, 0.0);
                t_checks++;
                if (fabs(r.downwind - calm.downwind) > (k == 2 ? 0.14 : 0.08) * calm.downwind || r.off > calm.off + 0.06 * calm.downwind || fabs(r.beyond - calm.beyond) > 0.35 * calm.beyond + 1500.0)
                    t_fail(__FILE__, __LINE__, "%s, %s, %d/%.0f: downwind %.0f ft away (%.0f in calm air), changing by %.0f (%.0f), base %.0f ft out (%.0f)", what[k], turn, from, kt, r.downwind, calm.downwind, r.off, calm.off, r.beyond, calm.beyond);
                t_checks++;
                if (r.touch > 12.0 || r.nose > 2.5 || r.jump > 2.0 || r.climb > 120.0 || r.around)
                    t_fail(__FILE__, __LINE__, "%s, %s, %d/%.0f: touches down %.0f ft beside the centre line, nose %.1f degrees off, turning %.1f in a step; lifts off to %.0f ft beside; around %d", what[k], turn, from, kt, r.touch, r.nose, r.jump, r.climb, r.around);
            }
        }
    T_CASE("gusts: small ones move it a little, and it lands");
    {
        round_ r = circuit("28L", "C172", "mlt", 300.0, 14.0, 8.0);
        T_ASSERT(r.touch < 25.0 && r.nose < 5.0 && !r.around);
        r = circuit("28L", "B738", "mrt", 240.0, 20.0, 12.0);
        T_ASSERT(r.touch < 25.0 && r.nose < 5.0 && !r.around);
    }
    T_CASE("more wind than it likes: the second time it lands on the centre line all the same");
    {
        round_ r = circuit("28L", "C172", "mlt", 185.0, 22.0, 0.0);
        T_ASSERT(r.around && r.touch < 20.0 && r.nose < 4.0);
        r = circuit("10R", "B738", "mlt", 275.0, 18.0, 0.0);
        T_ASSERT(r.around && r.touch < 20.0 && r.nose < 4.0);
    }
}

/* Who said that it goes around because of the wind, and how often. */
typedef struct {
    uint32_t id;
    int n;
} around;

static void on_around(void *ud, int kind, uint32_t id, uint32_t khz, const char *text)
{
    around *a = ud;
    (void)khz;
    if (kind == SBX_SAY_REPORT && play_like(text, TE(sweatbox_report_around_wind))) {
        a->id = id;
        a->n++;
    }
}

/* The limits that docs/sweatbox.md names: just under one it lands, above it goes around, once, and says why. */
static void too_much_wind(void)
{
    static const struct {
        const char *add;
        int from;            /* of the wind: degrees from the runway's course; 180: from behind */
        double kt, gust;
        int around;
    } v[] = {
        {"v s p 28L 3 C172", 90, 14, 0, 0}, {"v s p 28L 3 C172", 90, 16, 0, 1},  {"v s p 28L 3 C172", -90, 12, 8, 1},
        {"v s j 28L 3 C56X", 90, 24, 0, 0}, {"v s j 28L 3 C56X", -90, 26, 0, 1}, {"v l t 28L 3 DH8D", 90, 34, 0, 0},
        {"v l j 28L 3 B738", -90, 34, 0, 0}, {"v l j 28L 3 B738", 90, 36, 0, 1}, {"v l j 28L 3 B738", 90, 30, 14, 1},
        {"v l j 28L 3 B738", 180, 14, 0, 0}, {"v l j 28L 3 B738", 180, 16, 0, 1}, {"v s h 28L 3 AS50", 90, 30, 0, 0},
    };
    size_t k;
    T_CASE("too much wind for the runway: around once, with the reason, and then it lands");
    for (k = 0; k < N(v) + 1u; k++) { /* the last: along an approach, with a saved session in between */
        const int ils = k == N(v), goes = ils ? 1 : v[k].around;
        const char *what = ils ? "along the ILS" : v[k].add;
        sbx_sim *s = ils ? fly_world() : play_start(78);
        around said = {0, 0};
        uint32_t id;
        rwview rv;
        int i, landed = 0;
        s->cfg.say = on_around;
        s->cfg.ud = &said;
        T_ASSERT(rw_find(&s->f->g, "28L", &rv) == 0);
        blow(s, sbx_norm360(rv.course + (ils ? 90 : v[k].from)), ils ? 42.0 : v[k].kt, ils ? 0.0 : v[k].gust);
        id = play_add(s, ils ? "i l j -75 20 3000 B738" : v[k].add);
        if (ils) {
            OK(id, "app ils28l");
        } else {
            OK(id, "mlt");
            OK(id, "tg");
        }
        for (i = 0; i < 12000 && landed < (ils ? 1 : 2) && sbx_sim_get(s, id) != NULL; i++) {
            const int ground = play_at(s, id)->on_ground, n = said.n;
            play_step(s);
            landed += play_at(s, id)->on_ground && !ground;
            if (said.n > n) {
                t_checks++;
                if (landed > 0 || said.id != id || play_at(s, id)->on_ground || (ils && play_at(s, id)->alt_ft > sim_field(s) + 320.0))
                    t_fail(__FILE__, __LINE__, "%s: around after %d landings, said by %u, not %u", what, landed, (unsigned)said.id, (unsigned)id);
            }
            if (ils && said.n > n) { /* the flag goes with the session */
                buf x;
                char err[200] = "";
                sbx_sim *z = sbx_sim_new(&s->cfg);
                buf_init(&x, 16u << 20);
                T_EQ_INT(sbx_sim_save(s, &x), 0);
                if (sbx_sim_load(z, buf_slice(&x), err, sizeof err) != 0)
                    t_fail(__FILE__, __LINE__, "%s", err);
                give_nav(z);
                sbx_sim_set_paused(z, 0);
                buf_free(&x);
                sbx_sim_free(s);
                s = z;
                play_run(s, 120.0);
                OK(id, "app ils28l");
            }
        }
        t_checks++;
        if (said.n != goes || landed < (ils ? 1 : 2))
            t_fail(__FILE__, __LINE__, "%s: around %d times, not %d, and landed %d times; %s", what, said.n, goes, landed, play_at(s, id)->status);
        sbx_sim_free(s);
    }
}

/* The way on the runway until it flies, in feet, and the speeds then. */
static double run_ft(double from, double kt, double *ias, double *gs)
{
    sbx_sim *s = play_start(5);
    uint32_t id = play_add(s, "v s p @GA1 C172");
    rwview rv;
    double u0;
    int i;
    T_ASSERT(rw_find(&s->f->g, "28L", &rv) == 0);
    blow(s, from, kt, 0.0);
    OK(id, "taxi g1 m f b b7 28l cross 16");
    UNTIL(id, SBX_ST_HOLD_SHORT, 1200);
    OK(id, "pos");
    UNTIL(id, SBX_ST_POSITION, 200);
    u0 = rw_u(&rv, sim_get(s, id)->p);
    OK(id, "cto");
    for (i = 0; i < 1000 && play_at(s, id)->on_ground; i++) {
        *gs = play_at(s, id)->gs_kt;
        play_step(s);
    }
    T_ASSERT(!play_at(s, id)->on_ground);
    *ias = play_at(s, id)->ias_kt;
    u0 = rw_u(&rv, sim_get(s, id)->p) - u0;
    sbx_sim_free(s);
    return u0;
}

static void take_offs(void)
{
    double a, b, c, ia, ib, ic, ga, gb, gc;
    T_CASE("the take-off run: as long as it takes to have that airspeed");
    a = run_ft(275.0, 0.0, &ia, &ga);
    b = run_ft(275.0, 20.0, &ib, &gb);
    c = run_ft(185.0, 12.0, &ic, &gc);
    NEAR(ib, ia, 2.0);
    NEAR(ic, ia, 4.0);
    NEAR(gb, ga - 20.0, 3.0);
    t_checks++;
    if (!(b < 0.6 * a) || fabs(c - a) > 0.1 * a)
        t_fail(__FILE__, __LINE__, "%.0f ft in calm air, %.0f against 20 knots, %.0f with them across", a, b, c);
}

/* Several behind each other: as far apart as in calm air, or nearly. */
static void behind_each_other(void)
{
    static const double from[] = {275.0, 185.0, 5.0};
    size_t k;
    T_CASE("arrivals into the wind and across it: they keep apart, and all land");
    for (k = 0; k < N(from); k++) {
        sbx_sim *s = play_start(9);
        double least = 99.0;
        int i;
        blow(s, from[k], k == 0 ? 35.0 : 22.0, 0.0);
        OK(0, "arrivals 28l 6 5 j");
        T_EQ_INT((int)s->st.n, 6);
        play_heard[0] = '\0';
        for (i = 0; i < 5 * 1500; i++) {
            size_t a, b;
            play_step(s);
            for (a = 0; a + 1u < s->st.n; a++)
                for (b = a + 1u; b < s->st.n; b++)
                    if (!s->st.a[a].pub.on_ground && !s->st.a[b].pub.on_ground)
                        least = fmin(least, sbx_dist_nm(s->st.a[a].pub.pos, s->st.a[b].pub.pos));
        }
        T_EQ_INT((int)s->st.arrivals, 6);
        T_ASSERT(least > 2.2);
        sbx_sim_free(s);
    }
}

/* ---- the same, and nothing at once ------------------------------------------------------------------ */

static int same_flight(const sbx_ac *a, const sbx_ac *b)
{
    return memcmp(&a->pos, &b->pos, sizeof a->pos) == 0 && memcmp(&a->alt_ft, &b->alt_ft, sizeof a->alt_ft) == 0 && memcmp(&a->hdg, &b->hdg, sizeof a->hdg) == 0 &&
           memcmp(&a->gs_kt, &b->gs_kt, sizeof a->gs_kt) == 0 && memcmp(&a->track, &b->track, sizeof a->track) == 0 && memcmp(&a->bank, &b->bank, sizeof a->bank) == 0;
}

/* Things to do, for a session with several aircraft. */
static void busy(sbx_sim *s, int i)
{
    static const char *const v[] = {"arrivals 28l 3 5 jt", "add v s p 28R 4 C172", "add i l j -90 30 9000 A320", "add i l j LUMIX FL200 B738", "add v s h -100 6 1500 H60"};
    static const struct {
        int at;
        const char *line;
    } t[] = {{100, "tg"}, {300, "fh 180"}, {500, "orbit r"}, {700, "dct xdb"}, {900, "hfix xdb"}, {1100, "ga"}, {1300, "elc 28l"}, {1500, "spd 210"}, {1700, "cm 5000"}};
    size_t k;
    if (i == 0)
        for (k = 0; k < N(v); k++)
            (void)play_cmd(s, 0, v[k]);
    for (k = 0; k < N(t); k++)
        if (t[k].at == i && s->st.n > k % 5u)
            (void)play_cmd(s, s->st.a[k % s->st.n].pub.id, t[k].line);
}

static void calm(void)
{
    sbx_sim *s = fly_world(), *t = fly_world();
    size_t k;
    int i, off = 0;
    T_CASE("no wind and a wind of nothing: the same flights to the last bit");
    OK(0, "wind none");
    t->st.ms = s->st.ms;
    (void)play_cmd(t, 0, "wind calm");
    for (i = 0; i < 4000 && !off; i++) {
        busy(s, i);
        busy(t, i);
        play_step(s);
        sbx_sim_step(t);
        off = s->st.n != t->st.n;
        for (k = 0; k < s->st.n && !off; k++)
            off = !same_flight(&s->st.a[k].pub, &t->st.a[k].pub) || s->st.a[k].tas_kt > 0.0 || t->st.a[k].tas_kt > 0.0;
    }
    t_checks++;
    if (off)
        t_fail(__FILE__, __LINE__, "another flight at step %d", i);
    sbx_sim_free(s);
    sbx_sim_free(t);
}

/* Another wind at once: nobody is thrown about. */
static void other_winds(void)
{
    static const char *const v[] = {"wind 270/60", "wind none", "wind 090/40g60", "wind 180/5", "wind fl100 300/90", "wind none"};
    sbx_sim *s = fly_world();
    double most = 0.0;
    int i;
    T_CASE("another wind while they fly: they feel it little by little");
    for (i = 0; i < 7000; i++) {
        double was[16];
        size_t k, n = s->st.n;
        uint32_t id[16];
        busy(s, i);
        if (i > 0 && i % 900 == 0)
            OK(0, v[(size_t)(i / 900 - 1) % N(v)]);
        n = s->st.n < 16u ? s->st.n : 16u;
        for (k = 0; k < n; k++) {
            was[k] = s->st.a[k].pub.on_ground ? -1.0 : s->st.a[k].pub.gs_kt;
            id[k] = s->st.a[k].pub.id;
        }
        play_step(s);
        for (k = 0; k < n; k++) {
            const ac *c = sim_get(s, id[k]);
            if (c != NULL && was[k] >= 0.0 && !c->pub.on_ground)
                most = fmax(most, fabs(c->pub.gs_kt - was[k]));
        }
    }
    t_checks++;
    if (most > 2.0)
        t_fail(__FILE__, __LINE__, "%.1f knots in one step", most);
    sbx_sim_free(s);
}

static void saved(void)
{
    sbx_sim *s = fly_world(), *t = NULL;
    buf x, y;
    char err[200] = "";
    int i;
    T_CASE("saved in a wind: it goes on as if nothing had been");
    buf_init(&x, 16u << 20);
    buf_init(&y, 16u << 20);
    blow(s, 220.0, 30.0, 12.0);
    for (i = 0; i < 4000; i++) {
        busy(s, i);
        play_step(s);
        if (i == 1650) {
            t = sbx_sim_new(&s->cfg);
            T_EQ_INT(sbx_sim_save(s, &x), 0);
            if (sbx_sim_load(t, buf_slice(&x), err, sizeof err) != 0)
                t_fail(__FILE__, __LINE__, "%s", err);
            give_nav(t);
            sbx_sim_set_paused(t, 0);
        } else if (t != NULL) {
            busy(t, i);
            sbx_sim_step(t);
        }
    }
    buf_reset(&x);
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    T_EQ_INT(sbx_sim_save(t, &y), 0);
    T_EQ_INT((int)x.len, (int)y.len);
    T_ASSERT(x.len == y.len && memcmp(x.p, y.p, x.len) == 0);
    sbx_sim_free(s);
    sbx_sim_free(t);
    buf_free(&x);
    buf_free(&y);
}

/* ---- any wind ---------------------------------------------------------------------------------------- */

static uint64_t dice = 88172645463325252ull;
static unsigned roll(unsigned n)
{
    dice ^= dice << 13;
    dice ^= dice >> 7;
    dice ^= dice << 17;
    return (unsigned)((dice >> 11) % n);
}

static void any(void)
{
    int run;
    T_CASE("any wind up to 200 knots, for any aircraft: never absurd");
    for (run = 0; run < 40; run++) {
        static const char *const told[] = {"fh 090", "fh 270", "dct xdb", "dct banor kugan", "hfix lumix", "orbit l", "elc 28l", "erd 28r", "app ils28l", "ga", "cm 9000", "cm 2000", "spd 200", "return", "mlt", "tg", "arc xdb 12 l", "wind none", "wind 100/45g70", "wind 340/150", "wind 200/15"};
        sbx_sim *s = fly_world();
        size_t k;
        int i;
        double from = roll(360), kt = roll(run % 2 ? 200 : 60);
        blow(s, from, kt, roll(25));
        busy(s, 0);
        for (i = 0; i < 2500; i++) {
            if (roll(60) == 0 && s->st.n > 0) {
                k = roll((unsigned)s->st.n);
                (void)play_cmd(s, s->st.a[k].pub.id, told[roll(N(told))]);
            }
            play_step(s);
            for (k = 0; k < s->st.n; k++) {
                const ac *c = &s->st.a[k];
                if (!isfinite(c->pub.pos.lat) || !isfinite(c->pub.gs_kt) || !(c->pub.gs_kt >= 0.0) || !isfinite(c->slip)) {
                    t_fail(__FILE__, __LINE__, "run %d: %s", run, c->pub.status);
                    i = 9999;
                    break;
                }
            }
        }
        t_checks++;
        if (play_check.bad > 0) {
            t_fail(__FILE__, __LINE__, "run %d: %s", run, play_check.first);
            run = 1000;
        }
        sbx_sim_free(s);
    }
}

void suite_sbx_blown(void)
{
    airspeeds();
    triangle();
    vectors();
    routes();
    published();
    holds();
    entries();
    begins_with_a_hold();
    intercepts();
    descents();
    circuits();
    too_much_wind();
    take_offs();
    behind_each_other();
    calm();
    other_winds();
    saved();
    any();
}

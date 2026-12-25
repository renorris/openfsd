/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Landings on a field whose ground is higher or lower here than there, drawn by the model of the plug-in:
 * with "on the ground" as the network says it, and as ground.c times it. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "../native/ground.h"
#include "standin/plugmodel.h"
#define FT 3.28084
static int bad;
/* What the plug-in is sent: 0 the plain values; 1 by follow.c, begun as before; 2 begun with follow_start, as peers.c does. */
static int feed_by;
static double from_ft = 300; /* where a landing aircraft appears */
static void feed(follow *f, plug_ac *a, double t, double dt, double x, double alt, double ve, double vu)
{
    f_pose p = {0}, q;
    f_vel v;
    p.lat = 53.42; p.lon = -6.27 + x / 66000; p.alt_ft = alt; p.heading = 90; p.ve = ve; p.vu = vu;
    if (feed_by == 0) {
        plug_update(a, t, p.lat, p.lon, alt, 0, 0, 90, ve, vu, 0, 0, 0, 0);
        return;
    }
    q = p;
    if (feed_by == 2 && t < dt)
        follow_start(f, t, dt, dt, &p, &q, &v);
    else {
        follow_shift(&q, -dt / 2);
        follow_step(f, t, dt, &q, &v);
    }
    plug_update(a, t, q.lat, q.lon, q.alt_ft, q.pitch, q.bank, q.heading, v.vx, v.vy, v.vz, v.rp, v.ry, v.rr);
}
static const char *type_of(double stand, int right) { return !right ? "" : stand < 5 ? "C172" : stand > 15 ? "B772" : "A320"; }
static void land(double there, double here, double stand, int seen, int have, int ours, double *gap, double *late, double *early, double *jump)
{
    plug_ac a = {0};
    plug_gnd g = {0};
    f_ground f = {0};
    follow fo = {0};
    double t, dt = 1 / 40.0, h = from_ft, v = -12.4, down_at = -1, last = 1e9, x = 0;
    int told = 0;
    double v_sent = 0;
    double told_at = 0;
    if (seen) f.stand = stand;
    *gap = *late = *early = *jump = 0;
    for (t = 0; t < 60; t += dt) {
        int on, say;
        double alt, drawn;
        if (h > 0) { v = h > 40 ? -12.4 : -(2 + 10.4 * h / 40); h += v * dt; }
        if (h <= 0) { h = 0; v = 0; }
        on = h <= 0;
        if (on && down_at < 0) down_at = t;
        alt = there + stand + h;
        x += 72 * dt;
        {
            double vu = v / FT;
            say = ours ? ground_step(&f, t, type_of(stand, 1), on, have, alt - there, 140, &alt, &vu) : on;
            v_sent = vu;
        }
        if (say != told) { if (told_at <= 0) told_at = t + 0.05; if (t >= told_at) { told = say; told_at = 0; } } else told_at = 0;
        g.has_agl = 1; g.agl = ours ? f.agl : told ? 0 : 1000; g.ground = told;
        feed(&fo, &a, t, dt, x, alt, 72, v_sent);
        plug_frame(&a, t + dt / 2, dt);
        drawn = plug_ground(&g, &a, here, dt) - here;
        if (drawn < -0.001) { printf("below the ground\n"); bad = 1; }
        if (last < 1e8 && fabs((drawn - last) / dt) > *jump) *jump = fabs((drawn - last) / dt);
        last = drawn;
        if (drawn < 0.3 && *early <= 0 && down_at < 0) *early = t;
        if (down_at >= 0 && t - down_at < dt / 2) *gap = drawn;
        if (down_at >= 0 && drawn > 0.3) *late = t + dt - down_at;
    }
    if (*early > 0) *early = down_at - *early;
}
/* Everything that comes low and does not land, or not for long. */
enum { LOW20, LOW20_HARD, TOUCH_GO, BALKED5, HOVER10, HOVER3, HELI_FAST, FLOAT3, BALKED5_FAST, NCASES };
static const char *const names[] = {"low approach, rounds out at 20 ft", "low approach, level at 20 ft at once", "touch-and-go, 3 s on the ground",
                                    "balked landing at 5 ft", "helicopter, hovers at 10 ft for 60 s", "helicopter, hovers at 3 ft for 60 s, +-1 ft",
                                    "helicopter, 40 kt at 10 ft for 60 s", "floats at 3 ft for 20 s, then climbs",
                                    "balked at 5 ft, coming down at 8 ft/s"};
static void other(int which, double here)
{
    plug_ac a = {0};
    plug_gnd g = {0};
    f_ground f = {0};
    follow fo = {0};
    double t, dt = 1 / 40.0, h = 150, v = -12.4, gs = 140, turn = -1, low = 1e9, low_there = 1e9, below = 0, on_for = 0, worst = 0, x = 0;
    int told = 0, said = 0;
    double told_at = 0;
    for (t = 0; t < 100; t += dt) {
        int on = 0, say;
        double alt, vu, drawn, real;
        switch (which) {
        case LOW20: case BALKED5: case FLOAT3: {
            double to = which == LOW20 ? 20 : which == BALKED5 ? 5 : 3, stay = which == LOW20 ? 6 : which == FLOAT3 ? 20 : 0;
            if (turn < 0) { v = h > 45 ? -12.4 : -(0.3 + 12.1 * (h - to) / (45 - to)); if (which == BALKED5) v -= 2; if (h <= to + 0.3) turn = t; }
            else v = t - turn < stay ? 0 : v < 25 ? v + 8 * dt : 25;
            break; }
        case LOW20_HARD: if (h <= 20 && turn < 0) turn = t; v = turn < 0 ? -12.4 : t - turn < 6 ? 0 : 25; break;
        case BALKED5_FAST: if (h <= 5 && turn < 0) turn = t; v = turn < 0 ? -8 : v < 25 ? v + 16 * dt : 25; break;
        case TOUCH_GO: if (turn < 0) { v = h > 40 ? -12.4 : -(2 + 10.4 * h / 40); if (h <= 0) { turn = t; h = 0; } }
            if (turn >= 0) { on = t - turn < 3; v = on ? 0 : v < 25 ? v + 8 * dt : 25; } break;
        case HOVER10: case HOVER3: case HELI_FAST: {
            double to = which == HOVER3 ? 3 : 10;
            if (turn < 0) { v = h - to > 12 ? -12 : -(h - to) - 0.2; gs = which == HELI_FAST ? 60 : 60 * (h - to) / 150; if (h <= to + 0.1) turn = t; }
            else { v = t - turn > 60 ? 10 : which == HOVER3 ? cos(t - turn) : 0; gs = which == HELI_FAST ? 40 : 2; }
            break; }
        }
        h += v * dt;
        if (h > 160) break;
        alt = 242 + 10 + h; real = h; vu = v / FT;
        say = ground_step(&f, t, "A320", on, 1, 10 + h, gs, &alt, &vu);
        said |= say && !on;
        if (say != told) { if (told_at <= 0) told_at = t + 0.05; if (t >= told_at) { told = say; told_at = 0; } } else told_at = 0;
        g.has_agl = 1; g.agl = f.agl; g.ground = told;
        x += gs * 0.514 * dt;
        feed(&fo, &a, t, dt, x, alt, gs * 0.514, vu);
        plug_frame(&a, t + dt / 2, dt);
        drawn = plug_ground(&g, &a, 242 + here, dt) - (242 + here);
        if (drawn < low) low = drawn;
        if (real < low_there) low_there = real;
        if (!on && real > 1 && drawn < 0.3) { on_for += dt; if (on_for > worst) worst = on_for; } else on_for = 0;
        /* below its height above the ground there, although the ground here is not higher */
        if (!on && drawn < real - 1) below += dt;
    }
    printf("  %-45s %+3.0f ft: lowest %5.1f there, %5.1f here; too low for %4.1f s in all%s; on the ground %.1f s\n", names[which], here, low_there, low, below, said ? "" : " (never told)", worst);
    if (worst > (which == FLOAT3 ? 9 : which == BALKED5 || which == BALKED5_FAST ? 1 : which == TOUCH_GO ? 2 : 0) || ((which == HOVER10 || which == HOVER3) && said)) { printf("NOT GOOD\n"); bad = 1; }
}
int main(int c, char **v)
{
    static const double diff[] = {-25, -10, 0, 10, 25}, st[] = {3, 10, 18};
    int i, j, k;
    feed_by = c > 1 ? atoi(v[1]) : 2;
    from_ft = c > 2 ? atof(v[2]) : 300;
    printf("ground here - there | reference point | as the network says: gap, sinks for | ours: gap, late, on it before, fastest\n");
    for (i = 0; i < 5; i++) for (j = 0; j < 3; j++) for (k = 0; k < 2; k++) {
        double g0, l0, e0, j0, g1, l1, e1, j1;
        land(242, 242 + diff[i], st[j], 0, 1, 0, &g0, &l0, &e0, &j0);
        land(242, 242 + diff[i], st[j], k, 1, 1, &g1, &l1, &e1, &j1);
        printf("%+4.0f ft %2.0f ft %s | %5.1f ft %4.1f s | %4.1f ft %4.1f s, %4.1f s, %4.1f ft/s\n", diff[i], st[j], k ? "known " : "guess ", g0, l0, g1, l1, e1, j1);
        if (g1 > g0 + 0.01 || l1 > l0 + 0.01 || (g1 > 2 && l1 > 0.3)) { printf("worse\n"); bad = 1; }
    }
    { /* not known: exactly as before */
        double g0, l0, e0, j0, g1, l1, e1, j1;
        land(242, 230, 10, 0, 0, 0, &g0, &l0, &e0, &j0);
        land(242, 230, 10, 0, 0, 1, &g1, &l1, &e1, &j1);
        if (g0 != g1 || l0 != l1) { printf("have_ground 0 changes something\n"); bad = 1; }
    }
    printf("\nnot landings; height of the wheels above the ground there -> as drawn here (same ground, and 15 ft lower here)\n");
    for (i = 0; i < NCASES; i++) for (k = 0; k < 2; k++) other(i, k ? -15 : 0);
    { /* a take-off */
        f_ground f = {0};
        double vu = 0, alt = 250;
        ground_step(&f, 1, "A320", 1, 1, 9, 0, &alt, &vu);
        vu = 1;
        if (ground_step(&f, 2, "A320", 0, 1, 9.5, 140, &alt, &vu) != 0 || f.agl != 1000) { printf("take-off\n"); bad = 1; }
    }
    printf(bad ? "FAILED\n" : "ok\n");
    return bad;
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Aircraft near a ground that is higher or lower here than there, drawn by the model of the plug-in (standin/plugmodel.c),
 * 3.0.2 and 4.0.0-beta.9: with the altitude and "on the ground" as the network says them, and as ground.c has them. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../native/ground.h"
#include "standin/plugmodel.h"
#define FT 3.28084
#define FIELD 242.0
#define DT (1 / 40.0)
static int bad;
static void fail(const char *what) { printf("  NOT GOOD: %s\n", what); bad = 1; }

/* One aircraft from the glue to the screen. */
typedef struct {
    int plug, ours;
    plug_ac a;
    plug_gnd g;
    f_ground f;
    follow fo;
    int told;                     /* "on the ground" goes the long way round, 50 ms */
    double told_at;
    double sent_ground, ground_at, was_ground; /* the ground there, as the library says it */
    double t;
} flight;
static void begin(flight *x, int plug, int ours, double stand)
{
    memset(x, 0, sizeof *x);
    x->plug = plug;
    x->ours = ours;
    x->g.keep_s = plug == PLUG_LOW_KNOWS ? 3 : 1.75;
    x->ground_at = -1e9;
    ground_reset(&x->f);
    x->f.stand = stand;
}
/* The ground there is up to 3 s old, and eased in over 1 s. */
static double ground_told(flight *x, double there)
{
    double k;
    if (x->t - x->ground_at >= 3) {
        x->was_ground = x->ground_at < -1e8 ? there : x->sent_ground;
        x->sent_ground = there;
        x->ground_at = x->t;
    }
    k = x->t - x->ground_at;
    return k >= 1 ? x->sent_ground : x->was_ground + (x->sent_ground - x->was_ground) * k;
}
/* East of the start in m, altitude, m/s and ft/s of now; the ground there and here. Returns the altitude it is drawn at. */
static double frame(flight *x, const char *type, double east, double alt, double ve, double fps, int on, int have, int gear, double there, double here)
{
    f_pose p = {0}, q;
    f_vel v;
    int say = on;
    double height = alt - ground_told(x, there);
    p.lat = 53.42; p.lon = -6.27 + east / 66240; p.alt_ft = alt; p.heading = 90; p.ve = ve; p.vu = fps / FT;
    if (x->ours)
        say = ground_step(&x->f, x->plug, x->t, type, on, have && height < 500, height, gear);
    if (say != x->told) {
        if (x->told_at <= 0) x->told_at = x->t + 0.05;
        if (x->t >= x->told_at) { x->told = say; x->told_at = 0; }
    } else
        x->told_at = 0;
    x->g.has_agl = 1;
    x->g.agl = x->ours ? x->f.agl : 1000;
    x->g.ground = x->told;
    q = p;
    if (x->t < DT) {
        x->told = say;
        x->g.ground = say;
        follow_start(&x->fo, x->t, DT, DT, &p, &q, &v);
        x->f.shown = 1;
    } else {
        follow_shift(&q, -DT / 2);
        x->fo.below = x->ours ? x->f.below : 0;
        follow_step(&x->fo, x->t, DT, &q, &v);
    }
    plug_update(&x->a, x->t, q.lat, q.lon, q.alt_ft - x->fo.below, q.pitch, q.bank, q.heading, v.vx, v.vy, v.vz, v.rp, v.ry, v.rr);
    plug_ground_update(&x->g, &x->a, x->t);
    plug_frame(&x->a, x->t + DT / 2, DT);
    x->t += DT;
    return plug_ground(&x->g, &x->a, here, DT);
}
static const char *type_of(double stand) { return stand < 5 ? "C172" : stand > 15 ? "B772" : "A320"; }

typedef struct {
    double gap, late;     /* ft above the ground at the touchdown; s until it is down */
    double early;         /* s on the ground before it */
    double high, low;     /* ft/s that it is moved up or down beside its own way: above 50 ft, and below */
} seen;
/* From 300 ft at 12.4 ft/s. rise: ft/s that the ground comes up below it until `flat` s before the touchdown. */
static seen land(int plug, int ours, double diff, double stand, int known, int have, double rise, double flat)
{
    static double way[8000];
    flight x;
    seen r = {0, 0, 0, 0, 0};
    double h, v, t, down_at = 0, last = 1e9, first = -1;
    int n = 0, i;
    for (h = 300; h > 0; h += v * DT) { /* the wheels above the runway */
        v = h > 40 ? -12.4 : -(2 + 10.4 * h / 40);
        way[n++] = h;
    }
    down_at = n * DT;
    begin(&x, plug, ours, known ? stand : 0);
    for (i = 0; i < n + 800; i++) {
        double wheels = i < n ? way[i] : 0, fps = i + 1 < n ? (way[i + 1] - way[i]) / DT : 0, before, there, drawn, over;
        t = i * DT;
        before = down_at - flat - t;
        there = FIELD - (before > 0 ? before * rise : 0);
        drawn = frame(&x, type_of(stand), 72 * t, FIELD + wheels + stand, 72, fps, i >= n, have, 1, there, there + diff);
        over = drawn - (FIELD + diff + wheels); /* too high by */
        if (drawn < there + diff - 0.001) fail("below the ground");
        if (last < 1e8 && i < n + 200) {
            double m = fabs(over - last) / DT;
            if (wheels > 50) r.high = m > r.high ? m : r.high; else r.low = m > r.low ? m : r.low;
        }
        last = over;
        if (i < n && wheels > 1 && drawn - there - diff < 0.3) { if (first < 0) first = t; } else if (i < n && wheels > 1) first = -1;
        if (i == n) r.gap = drawn - there - diff;
        if (i >= n && drawn - there - diff > 0.3) r.late = t + DT - down_at;
    }
    if (first >= 0) r.early = down_at - first;
    return r;
}

/* Everything that comes low and does not land, or not for long: always as high above the ground here as above its own. */
enum { LOW20, LOW20_HARD, TOUCH_GO, BALKED5, HOVER10, HOVER3, HELI_FAST, FLOAT3, NCASES };
static const char *const names[] = {"low approach, rounds out at 20 ft", "low approach, level at 20 ft at once", "touch-and-go, 3 s on the ground",
                                    "balked landing at 5 ft", "helicopter, hovers at 10 ft for 60 s", "helicopter, hovers at 3 ft for 60 s, +-1 ft",
                                    "helicopter, 40 kt at 10 ft for 60 s", "floats at 3 ft for 20 s, then climbs"};
static void other(int plug, int which, double diff)
{
    flight x;
    double h = 300, v = -12.4, gs = 140, turn = -1, east = 0, worst = 0, low = 0, was = 1e9;
    begin(&x, plug, 1, 10);
    while (x.t < 160) {
        int on = 0, gear = 1;
        double drawn, over;
        switch (which) {
        case LOW20: case BALKED5: case FLOAT3: {
            double to = which == LOW20 ? 20 : which == BALKED5 ? 5 : 3, stay = which == LOW20 ? 6 : which == FLOAT3 ? 20 : 0;
            if (turn < 0) { v = h > 45 ? -12.4 : -(0.3 + 12.1 * (h - to) / (45 - to)); if (which == BALKED5) v -= 2; if (h <= to + 0.3) turn = x.t; }
            else v = x.t - turn < stay ? 0 : v < 25 ? v + 8 * DT : 25;
            break; }
        case LOW20_HARD: if (h <= 20 && turn < 0) turn = x.t; v = turn < 0 ? -12.4 : x.t - turn < 6 ? 0 : 25; break;
        case TOUCH_GO: if (turn < 0) { v = h > 40 ? -12.4 : -(2 + 10.4 * h / 40); if (h <= 0) { turn = x.t; h = 0; } }
            if (turn >= 0) { on = x.t - turn < 3; v = on ? 0 : v < 25 ? v + 8 * DT : 25; } break;
        default: {
            double to = which == HOVER3 ? 3 : 10;
            if (turn < 0) { v = h - to > 12 ? -12 : -(h - to) - 0.2; gs = which == HELI_FAST ? 60 : 60 * (h - to) / 290; if (h <= to + 0.1) turn = x.t; }
            else { v = x.t - turn > 60 ? 10 : which == HOVER3 ? cos(x.t - turn) : 0; gs = which == HELI_FAST ? 40 : 2; }
            break; }
        }
        if (turn >= 0 && !on && h > 60) gear = 0;
        if (turn >= 0 && h > 500) break;
        east += gs * 0.514 * DT;
        drawn = frame(&x, "A320", east, FIELD + 10 + h, gs * 0.514, v, on, 1, gear, FIELD, FIELD + diff);
        over = drawn - (FIELD + diff + h);
        if (h < 40 && fabs(over) > worst) worst = fabs(over);
        if (h < 40 && was < 1e8 && fabs(over - was) / DT > low) low = fabs(over - was) / DT;
        was = over;
        h += v * DT;
    }
    printf("  %-45s %+3.0f ft: below 40 ft at most %4.1f ft off, moved by at most %4.1f ft/s; at 500 ft %.1f ft off\n", names[which], diff, worst, low, fabs(was - 10 + diff));
    if (worst > 2.5) fail("not as high as it is");
    if (fabs(was - 10 + diff) > 0.5) fail("not back at its altitude");
}

/* First seen when it is low already, on its way down: from its true altitude to as high above the ground here as it is
 * above its own, and never past either. */
static void appears(int plug, double at, double diff)
{
    flight x;
    double h = at, low = 1e9, high = -1e9, off = 0;
    begin(&x, plug, 1, 10);
    (void)ground_step(&x.f, plug, -1, "A320", 0, 1, 10 + at, 1); /* it is known a while before the plug-in has made it */
    while (h > 3) {
        double v = h > 40 ? -12.4 : -(2 + 10.4 * h / 40), here = FIELD + diff, own = FIELD + 10 + h;
        double drawn = frame(&x, "A320", 72 * x.t, own, 72, v, 0, 1, 1, FIELD, here), wheels = drawn - here;
        off = wheels - h;
        /* the least and the most that it can be off its own height, beside "never below the ground" */
        if (wheels > 0.01 && off < low) low = off;
        if (off > high) high = off;
        if (x.t < 2 * DT && fabs(drawn - (own > here ? own : here)) > 1) fail("not at its altitude at first");
        h += v * DT;
    }
    printf("  first seen at %3.0f ft, %+3.0f ft: %5.1f to %5.1f ft off its height above the ground, %4.1f ft at last\n", at, diff, low, high, off);
    /* its altitude is that of the reference point, 10 ft up */
    if (low < fmin(0, 10 - diff) - 1 || high > fmax(0, 10 - diff) + 1) fail("past both");
    /* 8 s from 60 ft: one looks at the ground for 2 s first, and both come closer ever more slowly */
    if (fabs(off) > 0.5 + 0.08 * fabs(10 - diff)) fail("not as high as it is");
}

int main(void)
{
    static const double diff[] = {-40, -25, -10, 0, 10, 25, 40}, st[] = {3, 10, 18}, rises[][2] = {{0, 0}, {7.2, 10}, {7.2, 5}, {7.2, 3}};
    /* ft at the touchdown. The ground there is up to 4 s old, and the offset takes 2 s: right after a slope some is left */
    static const double most[] = {0.5, 1, 4, 10};
    int plug, i, j, k, w;
    for (plug = 0; plug < 2; plug++) {
        printf("\nplug-in of %s\n", plug == PLUG_LOW_KNOWS ? "4.0.0-beta.9" : "3.0.2");
        for (w = 0; w < 4; w++) {
            if (w == 0) printf("landings, flat ground\n");
            else printf("landings, the ground rises by 3 %% until %.0f s before the touchdown\n", rises[w][1]);
            printf("ground here - there | reference point | as the network says: gap, down after, on it before, moved above and below 50 ft | ours\n");
            for (i = 0; i < 7; i++) for (j = 0; j < 3; j++) for (k = 1; k >= 0; k--) {
                seen a = land(plug, 0, diff[i], st[j], k, 1, rises[w][0], rises[w][1]), b = land(plug, 1, diff[i], st[j], k, 1, rises[w][0], rises[w][1]);
                if (k == 0 && (w > 0 || (i != 1 && i != 5))) continue; /* a guess of it: some are enough */
                printf("%+4.0f ft %2.0f ft %s | %5.1f ft %4.1f s %4.1f s %5.1f %5.1f ft/s | %5.1f ft %4.1f s %4.1f s %5.1f %5.1f ft/s\n", diff[i], st[j], k ? "known" : "guess",
                       a.gap, a.late, a.early, a.high, a.low, b.gap, b.late, b.early, b.high, b.low);
                if (b.gap > most[w] + (k ? 0 : 2) || b.early > (k ? 0.1 : 1)) fail("not down when it is down");
                if (w == 0 && k && b.late > 0.1) fail("it sinks onto the ground after the touchdown");
                if (w == 0 && k && b.low > 2) fail("it snaps");
            }
        }
        { /* the ground there is not known: as before */
            seen a = land(plug, 0, -12, 10, 0, 0, 0, 0), b = land(plug, 1, -12, 10, 0, 0, 0, 0);
            if (memcmp(&a, &b, sizeof a) != 0) fail("without the ground there something is different");
        }
        printf("first seen low\n");
        for (i = 0; i < 7; i++) { appears(plug, 140, diff[i]); appears(plug, 60, diff[i]); }
        printf("not landings\n");
        for (i = 0; i < NCASES; i++) for (k = 0; k < 3; k++) other(plug, i, k == 0 ? 0 : k == 1 ? -25 : 25);
    }
    printf(bad ? "FAILED\n" : "ok\n");
    return bad;
}

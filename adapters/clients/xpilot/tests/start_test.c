/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The first seconds of an aircraft, follow.c against the plug-in's motion (standin/plugmodel.c), at 250 kt
 * and with exact poses: how far the drawn one is from the true one along its way, and the largest change of that from
 * one frame to the next (what an eye would see as a step).
 *   old      motion from the first tick on, without knowing when the aircraft is made; made at an older place
 *   confirm  motion only when the plug-in has said that it is there, then caught up over 0.2 s
 *   new      follow_start: the motion goes out right behind the order to make it
 *   again    new, but in flight: taken away after two seconds because its type came late, made again 0.4 s later */
#include "../native/follow.h"
#include "standin/plugmodel.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#define RAD 0.017453292519943295
#define M_DEG 111194.92664455873
#define V 128.6
#define TICK 0.0333
enum { OLD, CONFIRM, NEW, AGAIN };
static unsigned rs = 1;
static double rnd(void) { rs = rs * 1103515245u + 12345u; return ((rs >> 8) & 0xffff) / 65536.0; }
static void truth(int turn, double t, f_pose *p)
{
    double h0 = 70 * RAD, w = 3 * RAD, h = turn ? h0 + w * t : h0, n, e;
    memset(p, 0, sizeof *p);
    n = turn ? V / w * (sin(h) - sin(h0)) : V * t * cos(h0);
    e = turn ? V / w * (cos(h0) - cos(h)) : V * t * sin(h0);
    if (turn) { p->bank = 25; p->yaw_rate = 3 * cos(25 * RAD); p->pitch_rate = 3 * sin(25 * RAD); }
    p->heading = h / RAD; p->alt_ft = 5000;
    p->lat = 53.44 + n / M_DEG; p->lon = -6.25 + e / (M_DEG * cos(p->lat * RAD));
    p->vn = V * cos(h); p->ve = V * sin(h);
}
static double along(const plug_ac *a, const f_pose *p, double *off)
{
    double n = (a->lat - p->lat) * M_DEG, e = (a->lon - p->lon) * M_DEG * cos(p->lat * RAD), h = p->heading * RAD;
    *off = hypot(n, e);
    return n * cos(h) + e * sin(h);
}
typedef struct { double t; int add; f_pose p; f_vel v; } msg;
typedef struct { double first, half, two, step; } res;
/* age: how old the place is that the order to make it holds; split: s between that order and the first motion */
static res run(int kind, int turn, double fps, double age, double split)
{
    msg q[600];
    plug_ac a;
    follow f;
    res r = {0, 0, 0, 0};
    double frame = 1 / fps, t = 1 + rnd() * frame, last = t - frame, tick = 1 + rnd() * TICK, order = tick + (kind == OLD ? TICK * rnd() : 0.002), born = -1, was = 0;
    int nq = 0, iq = 0, ordered = 0, started = 0, mode = kind == AGAIN ? NEW : kind;
    double cut = kind == AGAIN ? 3 + rnd() * TICK : 1e9;

    memset(&a, 0, sizeof a);
    follow_reset(&f);
    while (t < (kind == AGAIN ? 7 : 5)) {
        /* the client, until this frame */
        for (;;) {
            f_pose p, x;
            if (!ordered && order <= t && order <= tick) {
                truth(turn, order - age, &p);
                memset(&q[nq], 0, sizeof q[nq]);
                q[nq].t = order; q[nq].add = 1; q[nq++].p = p;
                ordered = 1;
                if (mode == NEW) {
                    truth(turn, order, &p);
                    q[nq].t = order + split; q[nq].add = 0;
                    follow_start(&f, order, TICK, frame, &p, &q[nq].p, &q[nq].v);
                    nq++;
                    started = 1;
                    if (tick < order + split) tick = order + split;
                }
                continue;
            }
            if (tick > t) break;
            if (started && tick >= cut) { /* as anew() in peers.c: deleted, and made again at the first tick after 0.4 s */
                memset(&q[nq], 0, sizeof q[nq]);
                q[nq].t = tick; q[nq++].add = 2;
                cut = 1e9; ordered = started = 0;
                while (tick < q[nq - 1].t + 0.4) tick += TICK;
                order = tick;
                continue;
            }
            truth(turn, tick, &p); x = p; follow_shift(&x, -frame / 2);
            if (mode == OLD || (mode == NEW && started)) {
                q[nq].t = tick; q[nq].add = 0; q[nq].p = x;
                if (mode == NEW && tick < order + frame)
                    follow_start(&f, tick, TICK, frame, &p, &q[nq].p, &q[nq].v);
                else
                    follow_step(&f, tick, TICK, &x, &q[nq].v);
                nq++;
            } else if (mode == CONFIRM && born >= 0 && tick > born + 0.002) {
                if (!f.on) { f_pose b = x; f_vel v; b.lat = a.lat; b.lon = a.lon; b.vn = b.ve = b.vu = b.yaw_rate = b.pitch_rate = 0; b.heading = a.hdg;
                    follow_step(&f, born, TICK, &b, &v); f.dlat = f.dlon = f.dalt = f.rp = f.ry = f.rr = 0; }
                q[nq].t = tick; q[nq].add = 0; q[nq].p = x;
                follow_step(&f, tick, tick - born < 0.6 ? 0.2 : TICK, &x, &q[nq].v);
                nq++;
            }
            tick += TICK;
        }
        for (; iq < nq && q[iq].t <= t; iq++)
            if (q[iq].add == 2) { memset(&a, 0, sizeof a); born = -1; r.step = 0; }
            else if (q[iq].add || a.seen)
                plug_update(&a, t, q[iq].p.lat, q[iq].p.lon, q[iq].p.alt_ft, q[iq].p.pitch, q[iq].p.bank, q[iq].p.heading, q[iq].v.vx, q[iq].v.vy, q[iq].v.vz, q[iq].v.rp, q[iq].v.ry, q[iq].v.rr);
        plug_frame(&a, t, t - last);
        if (a.drawn) {
            f_pose p; double off, e;
            truth(turn, t, &p); e = along(&a, &p, &off);
            if (born < 0) { born = t; r.first = e; }
            else if (t < born + 3 && fabs(e - was) > r.step) r.step = fabs(e - was);
            if (t <= born + 0.5) r.half = e;
            if (t <= born + 2) r.two = e;
            was = e;
        }
        last = t;
        t += frame * (0.85 + 0.3 * rnd());
    }
    return r;
}
int main(void)
{
    static const char *const names[] = {"old", "confirm", "new", "again"};
    static const struct { double age, split; const char *what; } c[] = {
        {TICK, 0, "as measured: the order holds a place 33 ms old"},
        {3, 0, "old order: its type was only known after 3 s (new: never)"},
        {TICK, 1, "a frame comes between the order and the motion"} };
    int k, m, turn, i, bad = 0;
    double fps;
    for (k = 0; k < 3; k++) {
        printf("%s\n                            first frame       after 0.5 s        after 2 s      largest step\n", c[k].what);
        for (fps = 20; fps <= 60; fps += 20)
            for (turn = 0; turn < 2; turn++)
                for (m = OLD; m <= AGAIN; m++) {
                    double lo[3] = {9e9, 9e9, 9e9}, hi[3] = {-9e9, -9e9, -9e9}, step = 0;
                    if (k == 2 && m < NEW) continue;
                    if (k == 1 && m >= NEW) continue;
                    for (i = 0; i < 400; i++) {
                        res r = run(m, turn, fps, m >= NEW ? 0.005 : c[k].age, k == 2 ? 1 / fps : c[k].split);
                        double v[3]; int j; v[0] = r.first; v[1] = r.half; v[2] = r.two;
                        for (j = 0; j < 3; j++) { lo[j] = fmin(lo[j], v[j]); hi[j] = fmax(hi[j], v[j]); }
                        step = fmax(step, r.step);
                        (void)names;
                    }
                    printf("%2.0f fps %-8s %-7s %7.1f..%5.1f m  %7.1f..%5.1f m  %7.1f..%5.1f m  %6.2f m\n", fps, turn ? "turn" : "straight", names[m], lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], step);
                    if (m >= NEW && k == 0 && (fmax(-lo[0], hi[0]) > V / fps * 0.75 || step > V / fps * 0.12)) bad = 1;
                }
    }
    puts(bad ? "FAILED" : "ok");
    return bad;
}

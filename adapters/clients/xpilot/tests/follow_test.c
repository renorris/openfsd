/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* follow.c against the plug-in's motion (standin/plugmodel.c): how far is the drawn aircraft from the true
 * track, by feed rate and method, with frame times and send times that jitter. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../native/follow.h"
#include "standin/plugmodel.h"

#define RAD 0.017453292519943295
#define M_DEG 111194.92664455873
static unsigned rs = 1;
static double rnd(void) { rs = rs * 1103515245u + 12345u; return ((rs >> 8) & 0xffff) / 65536.0; }

/* The true track: 250 kt. 0 straight, 1 a 3 degrees/s turn at 25 degrees of bank, 2 a climb, 3 a roll in and
 * out (15 degrees/s), 4 straight with a 30 m correction blended over 300 ms, as the library does it. */
static void truth(int k, double t, f_pose *p)
{
    static double cache_t = -1, n, e; static int cache_k = -1;
    double v = 128.6, dt = 0.0005, h, x;
    memset(p, 0, sizeof *p);
    if (cache_k != k || t < cache_t) { cache_k = k; cache_t = 0; n = e = 0; }
    p->pitch = 2;
    p->heading = 70;
    p->alt_ft = 8000;
    if (k == 1) { double c = cos(2 * RAD); /* level turn: only the heading changes */
        p->yaw_rate = 3 * cos(25 * RAD) * c; p->pitch_rate = 3 * sin(25 * RAD) * c; p->bank_rate = -3 * sin(2 * RAD); p->bank = 25; p->heading = fmod(70 + 3 * t, 360); }
    if (k == 2) { p->vu = 12; p->alt_ft += 12 * t / 0.3048; p->pitch = 7; }
    if (k == 3) {
        x = fmod(t, 8);
        p->bank = x < 2 ? 15 * x : x < 4 ? 30 : x < 6 ? 30 - 15 * (x - 4) : 0;
        p->bank_rate = x < 2 ? 15 : x < 4 ? 0 : x < 6 ? -15 : 0;
    }
    if (k == 1) { /* exact circle */
        double w = 3 * RAD, h0 = 70 * RAD;
        n = v / w * (sin(h0 + w * t) - sin(h0));
        e = v / w * (cos(h0) - cos(h0 + w * t));
    } else {
        h = 70 * RAD;
        n = v * t * cos(h);
        e = v * t * sin(h);
    }
    (void)dt;
    h = p->heading * RAD;
    p->vn = v * cos(h);
    p->ve = v * sin(h);
    if (k == 4) { /* off by 30 m until 20 s, then blended */
        x = t < 20 ? 30 : t < 20.3 ? 30 * (20.3 - t) / 0.3 : 0;
        n += x;
    }
    p->lat = 53.42 + n / M_DEG;
    p->lon = -6.27 + e / (M_DEG * cos(p->lat * RAD));
    cache_t = t;
}

typedef struct { double pos, along, att, step, late; } res;

/* mode 0: the plain pose; 1: follow; 2: follow with the lead of half a frame taken out */
static res run(int k, double hz, double fps, int mode, double from)
{
    plug_ac a; follow f; f_pose p, q; f_vel v; res r;
    double t = 0, send = 0, last = 0, plat = 0, plon = 0, pn = 0, pe = 0; int have = 0;
    memset(&a, 0, sizeof a); follow_reset(&f); memset(&r, 0, sizeof r);
    rs = 7;
    while (t < 40) {
        double dt = (0.8 + 0.4 * rnd()) / fps;
        t += dt;
        while (send <= t) { /* sent while the last frame was drawn, taken by this one */
            truth(k, send, &p);
            if (mode == 2)
                follow_shift(&p, -0.5 / fps);
            if (mode) {
                follow_step(&f, send, 1 / hz, &p, &v);
            } else {
                v.vx = p.ve; v.vy = p.vu; v.vz = p.vn;
                v.rp = p.pitch_rate * RAD; v.ry = p.yaw_rate * RAD; v.rr = p.bank_rate * RAD;
            }
            plug_update(&a, t - dt, p.lat, p.lon, p.alt_ft, p.pitch, p.bank, p.heading, v.vx, v.vy, v.vz, v.rp, v.ry, v.rr);
            last = send;
            send += (0.85 + 0.3 * rnd()) / hz;
        }
        (void)last;
        plug_frame(&a, t, dt);
        truth(k, t, &q);
        {
            double c = cos(q.lat * RAD), dn = (a.lat - q.lat) * M_DEG, de = (a.lon - q.lon) * M_DEG * c;
            double du = (a.alt - q.alt_ft) * 0.3048, h = q.heading * RAD, d = sqrt(dn * dn + de * de + du * du);
            double at = fabs(remainder(a.hdg - q.heading, 360)), x;
            double n = a.lat * M_DEG, e = a.lon * M_DEG * c;
            x = fabs(a.pitch - q.pitch); at = x > at ? x : at;
            x = fabs(a.bank - q.bank); at = x > at ? x : at;
            if (t > from) {
                if (d > r.pos) r.pos = d;
                if (at > r.att) r.att = at;
                x = dn * cos(h) + de * sin(h);
                r.along += x; r.late += 1;
                if (have) { /* drawn movement in this frame against 128.6 m/s */
                    x = fabs(hypot(n - pn, e - pe) - 128.6 * dt);
                    if (x > r.step) r.step = x;
                }
            }
            pn = n; pe = e; have = 1; (void)plat; (void)plon;
        }
    }
    r.along /= r.late;
    return r;
}

int main(void)
{
    static const char *const kn[] = {"straight", "turn 3/s", "climb", "roll 15/s", "30 m correction"};
    static const char *const mn[] = {"plain", "follow", "follow, no lead"};
    static const double hzs[] = {5, 10, 30};
    int k, m, h, bad = 0;
    printf("%-16s %-18s %4s | position m (worst)  along m (mean)  attitude deg (worst)  worst frame step off by m\n", "track", "method", "Hz");
    for (k = 0; k < 5; k++)
        for (m = 0; m < 3; m++)
            for (h = 0; h < 3; h++) {
                res r = run(k, hzs[h], 40, m, k == 4 ? 20.5 : 12);
                printf("%-16s %-18s %4.0f | %8.2f %16.2f %18.2f %22.3f\n", kn[k], mn[m], hzs[h], r.pos, r.along, r.att, r.step);
                if (m == 2 && h == 2 && (r.pos > 1.5 || r.att > 1.0)) bad = 1;
            }
    printf(bad ? "FAILED\n" : "ok\n");
    return bad;
}

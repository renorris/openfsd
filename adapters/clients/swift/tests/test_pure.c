/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../native/sw_pure.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("%s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* A true flight, 240 kt with a constant turn, sampled exactly as the glue does it. */
static oa_pose fly(double t, double yaw_dps)
{
    oa_pose p;
    memset(&p, 0, sizeof p);
    double v = 240 * 0.514444, r = 6371008.8, w = yaw_dps * M_PI / 180, n, e;
    if (yaw_dps == 0) { n = v * t; e = 0; }
    else { n = v / w * sin(w * t); e = v / w * (1 - cos(w * t)); }
    p.lat = 53.42 + n / r * 180 / M_PI;
    p.lon = -6.27 + e / (r * cos(53.42 * M_PI / 180)) * 180 / M_PI;
    p.vn = v * cos(w * t);
    p.ve = v * sin(w * t);
    p.vu = 5;
    p.alt_ft = 3000 + 5 * t / 0.3048;
    p.heading = fmod(yaw_dps * t + 360, 360);
    p.yaw_rate = yaw_dps;
    return p;
}

/* What the gate lets through of a simulator with that many frames a second; *most: in any one second. */
static double gate(double fps, double jitter, int *most)
{
    sw_gate g;
    double taken[4000];
    int n = 0;
    memset(&g, 0, sizeof g);
    for (int i = 0; i < fps * 60 && n < 4000; i++) {
        double t = 5e6 + i * 1000 / fps + jitter * ((i * 7919) % 13) / 13;
        if (sw_gate_open(&g, t)) taken[n++] = t;
    }
    *most = 0;
    for (int i = 0, j = 0; i < n; i++) {
        while (taken[i] - taken[j] >= 1000) j++;
        if (i - j + 1 > *most) *most = i - j + 1;
    }
    return n / 60.0;
}

/* Runs the feed on a jittery timer; returns the largest position error of a handed-over moment, in metres. */
static double run(double yaw, double dist0, double dist1, int *count, int *bad_order, int64_t *least_ahead)
{
    sw_feed f = { 0, 0 };
    int64_t base = 1766500000000, last = 0, worst_ahead = 1 << 30;
    double err = 0;
    *count = *bad_order = 0;
    for (int64_t t = 0; t < 60000; t += 90 + t * 7 % 23) {
        int ahead;
        double dist = dist0 + (dist1 - dist0) * (double)t / 60000;
        if (f.last_ms && f.last_moment_ms - (base + t) < worst_ahead) worst_ahead = f.last_moment_ms - (base + t);
        if (!sw_feed_due(&f, base + t, dist, 0, &ahead)) continue;
        oa_pose now = fly((double)t / 1000, yaw), then, truth = fly((double)(t + ahead) / 1000, yaw);
        sw_predict(&now, ahead / 1000.0, &then);
        double d = sw_distance_nm(then.lat, then.lon, truth.lat, truth.lon) * 1852;
        if (d > err) err = d;
        if (fabs(then.alt_ft - truth.alt_ft) > 0.01) err = 1e9;
        sw_feed_done(&f, base + t, ahead);
        if (f.last_moment_ms <= last) (*bad_order)++;
        last = f.last_moment_ms;
        (*count)++;
    }
    *least_ahead = worst_ahead;
    return err;
}

/* The other pilot lands at 70 m/s; its runway is 59 ft (18 m) lower than ours. The glue's steps in the glue's order, with
 * swift's rule about the ground (only when it knows it) and what X-Plane's plug-in does by itself: nothing below the real ground. */
static void landing(const char *what, double its, double first_s, double every_ms)
{
    const double ours = 243, wheels = 8;
    sw_ground_seen seen = {0};
    double shift = 0, sunk = 0, next = first_s * 1000, below = 0, high = 0, step = 0, was = NAN, ms, touch = NAN, late = 0;
    for (ms = 0; ms <= 130000; ms += 20) {
        double agl = fmax(0, 1200 - ms / 1000 * 12), alt = its + agl + wheels, lon = -6.27 - ms / 1000 * 70 / 66000 * (agl > 0), answer = NAN, ground, sent, drawn, down = fmin(1, fmax(0, (ms - 100000) / 1000));
        if (ms >= next) { answer = ours; next = ms + every_ms; }
        ground = sw_ground_below(&seen, answer, 53.42, lon, ms);
        shift = sw_ground_ease(shift, isfinite(ground) ? sw_ground_shift(alt, its, ground) : 0, 20);
        sent = alt + shift;
        if (isfinite(ground) && (sent < ground + wheels)) sent = ground + wheels;
        if (isfinite(ground)) sent += down * (ground + wheels - sent);
        else sent -= sunk = sw_ground_sink(sunk, down, 20);
        drawn = fmax(sent, ours + wheels);
        if (down <= 0 && sent - ours - wheels < below) below = sent - ours - wheels;
        if (down >= 1 && drawn - ours - wheels > high) high = drawn - ours - wheels;
        if (drawn - ours - wheels > 0.1) late = fmax(0, ms / 1000 - 100);
        if (isfinite(was) && fabs(drawn - was) > step) step = fabs(drawn - was);
        if (isnan(touch) && drawn <= ours + wheels + 0.5) touch = ms / 1000;
        was = drawn;
    }
    printf("landing, %s: written up to %.1f ft below our runway before touchdown, drawn on it from %.1f s (it touches down at 100.0), floats at most %.1f ft from 1 s after, down %.1f s after, "
           "largest step seen %.2f ft\n", what, -below, touch, high, late, step);
    /* where our ground is lower and not known it comes down to it slowly: 59 ft at 25 ft/s */
    CHECK(step < 1 && (its > ours && first_s > 0 ? late < 2.6 : high < 0.1));
    CHECK(first_s > 0 || below > -0.5);
}

int main(void)
{
    int n, bad, ahead;
    int64_t least;
    char b[64];

    double e = run(0, 5, 5, &n, &bad, &least);
    printf("near, straight: %d positions, error %.3f m, never less than %lld ms ahead\n", n, e, (long long)least);
    CHECK(e < 0.5 && !bad && n >= 50 && least > 0);
    e = run(3, 5, 5, &n, &bad, &least);
    printf("near, 3 deg/s:  %d positions, error %.3f m, never less than %lld ms ahead\n", n, e, (long long)least);
    CHECK(e < 0.5 && !bad && least > 0);
    e = run(3, 60, 60, &n, &bad, &least);
    printf("far, 3 deg/s:   %d positions, error %.3f m, never less than %lld ms ahead\n", n, e, (long long)least);
    CHECK(e < 0.5 && !bad && n < 25 && least > 0);
    e = run(3, 30, 0, &n, &bad, &least);
    printf("coming near:    %d positions, never less than %lld ms ahead\n", n, (long long)least);
    CHECK(!bad && least > 0);
    e = run(3, 0, 30, &n, &bad, &least);
    printf("going away:     %d positions, never less than %lld ms ahead\n", n, (long long)least);
    CHECK(!bad && least > 0);

    sw_feed f = { 0, 0 };
    CHECK(sw_feed_due(&f, 1000000, 5, 1, &ahead) && ahead == SW_NEAR_AHEAD_MS);
    sw_feed_done(&f, 1000000, ahead);
    CHECK(!sw_feed_due(&f, 1000010, 5, 0, &ahead));
    CHECK(sw_feed_due(&f, 1000010, 5, 1, &ahead) && 1000010 + ahead == 1000000 + SW_NEAR_AHEAD_MS + SW_MIN_GAP_MS);

    static const double fps[] = { 18, 24, 30, 35, 45, 50, 60, 75, 90, 120, 144 };
    for (size_t i = 0; i < sizeof fps / sizeof *fps; i++) {
        int most, most_j;
        double hz = gate(fps[i], 0, &most), hz_j = gate(fps[i], 9, &most_j);
        printf("gate, %3.0f frames/s: %.1f Hz (at most %d in a second), with 9 ms jitter %.1f Hz (%d)\n",
               fps[i], hz, most, hz_j, most_j);
        CHECK(most <= 30 && most_j <= 30);
        CHECK(fps[i] < 30 ? hz > fps[i] - 0.1 : hz > 28 && hz_j > 26);
    }

    oa_pose p = fly(0, 0), q;
    p.paused = 1;
    sw_predict(&p, 1.5, &q);
    CHECK(q.lat == p.lat && q.alt_ft == p.alt_ft);
    p.paused = 0;
    p.lat = 0; p.lon = 179.9999; p.vn = 0; p.ve = 250;
    sw_predict(&p, 1, &q);
    CHECK(q.lon < -179.99);
    p.heading = 359; p.yaw_rate = 3; p.bank = 0; p.bank_rate = 4;
    sw_predict(&p, 1, &q);
    CHECK(fabs(q.heading - 2) < 1e-9 && fabs(q.bank - 4) < 1e-9);
    p.bank = 179; p.yaw_rate = 0;
    sw_predict(&p, 1, &q);
    CHECK(fabs(q.bank + 177) < 1e-9);
    /* a level turn, 3 deg/s with 25 degrees of bank: body rates give the heading rate and nothing else */
    p.heading = 90; p.bank = 25; p.pitch = 0; p.bank_rate = 0;
    p.pitch_rate = 3 * sin(25 * M_PI / 180); p.yaw_rate = 3 * cos(25 * M_PI / 180);
    sw_predict(&p, 2, &q);
    CHECK(fabs(q.heading - 96) < 1e-9 && fabs(q.bank - 25) < 1e-9 && fabs(q.pitch) < 1e-9);

    /* swift: nose down, left wing down and nose right are positive */
    oa_own o;
    memset(&o, 0, sizeof o);
    sw_own_velocity((double[]){ 10, 2, 100 }, (double[]){ -0.1, -0.2, 0.3 }, &o);
    CHECK(o.ve == 10 && o.vu == 2 && o.vn == 100 && o.have_velocity);
    CHECK(fabs(o.pitch_rate - 5.7295779513) < 1e-6 && fabs(o.bank_rate - 11.4591559026) < 1e-6 &&
          fabs(o.yaw_rate - 17.1887338539) < 1e-6);

    CHECK(sw_channel_khz(118020) == 118025 && sw_channel_khz(118025) == 118025 && sw_channel_khz(121500) == 121500);
    CHECK(sw_channel_khz(122800) == 122800 && sw_channel_khz(118005) == 118005 && sw_channel_khz(136970) == 136975);
    CHECK(sw_sim_type(1) == 9 && sw_sim_type(4) == 15 && sw_sim_type(64) == 11 && sw_sim_type(0) == 0 && sw_sim_type(9) == 0);

    static const struct { const char *in; int ifr; const char *out; } alt[] = {
        { "24000", 1, "FL240" }, { "240", 1, "FL240" }, { "FL350", 1, "FL350" }, { "4500", 0, "4500ft" },
        { "4500", 1, "FL045" }, { "5500", 0, "FL055" }, { "", 1, "" }, { " 90 ", 1, "FL090" }, { "123456789", 1, "123456789" },
    };
    for (size_t i = 0; i < sizeof alt / sizeof *alt; i++) {
        sw_plan_altitude(alt[i].in, alt[i].ifr, b, sizeof b);
        CHECK(!strcmp(b, alt[i].out));
    }
    sw_plan_altitude(NULL, 1, b, sizeof b);
    CHECK(!b[0]);
    CHECK(sw_hhmm_minutes("0930") == 570 && sw_hhmm_minutes("930") == 570 && sw_hhmm_minutes("0") == 0);
    CHECK(sw_hhmm_minutes("2400") == -1 && sw_hhmm_minutes("1260") == -1 && sw_hhmm_minutes("") == -1 && sw_hhmm_minutes(NULL) == -1);
    int64_t mid = (int64_t)1766448000000; /* 2025-12-23 00:00:00 UTC */
    CHECK(sw_minutes_to_ms(570, mid + 9 * 3600000) == mid + 570 * 60000);
    CHECK(sw_minutes_to_ms(10, mid + 23 * 3600000) == mid + 86400000 + 600000);
    CHECK(sw_minutes_to_ms(1430, mid + 3600000) == mid - 600000);

    sw_clean_text("Dub\x01lin\r\n \xe2\x80\xaeNet\xff \xc3\xa9", 40, b, sizeof b);
    CHECK(!strcmp(b, "Dublin Net \xc3\xa9"));
    sw_clean_text("abcdef", 3, b, sizeof b);
    CHECK(!strcmp(b, "abc"));
    sw_clean_text("ab\xc3\xa9", 40, b, 4);
    CHECK(!strcmp(b, "ab"));
    static const uint16_t u[] = { 'A', 0xe9, 0x20ac, 0xd83d, 0xde00, 0xd800, 'z' };
    CHECK(sw_utf16_to_utf8(u, 7, b, sizeof b) == 14 && !strcmp(b, "A\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80\xef\xbf\xbdz"));
    CHECK(sw_utf16_to_utf8(u, 7, b, 4) == 3);

    CHECK(sw_ground_shift(300, 200, 260) == 48);          /* 100 ft up: four fifths of 60 ft */
    CHECK(sw_ground_shift(200, 200, 170) == -30 && sw_ground_shift(195, 200, 170) == -30);
    CHECK(sw_ground_shift(700, 200, 260) == 0 && sw_ground_shift(5000, 200, 260) == 0);
    CHECK(sw_ground_shift(300, 200, 900) == 0);

    landing("its runway 59 ft lower, an answer every second", 184, 0, 1000);
    landing("lower, no answer at all", 184, 1e9, 1000);
    landing("lower, the first answer 10 s after touchdown", 184, 112, 1000);
    landing("lower, answers every 4 s", 184, 0, 4000);
    landing("its runway 59 ft higher, an answer every second", 302, 0, 1000);
    landing("higher, no answer at all", 302, 1e9, 1000);
    landing("higher, the first answer 10 s after touchdown", 302, 112, 1000);

    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}

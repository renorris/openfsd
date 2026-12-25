/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Known tracks and the comparison with them: for simtest.c and simc.c, on the same clock. */
#ifndef SIMTRACK_H
#define SIMTRACK_H

#define RAD (M_PI / 180.0)
#define EARTH 6371008.8
#define STEP 0.01

/* ---- time ---------------------------------------------------------------- */

static double unix_s(void)
{
    FILETIME f;
    ULARGE_INTEGER u;
    GetSystemTimePreciseAsFileTime(&f);
    u.LowPart = f.dwLowDateTime;
    u.HighPart = f.dwHighDateTime;
    return (double)(u.QuadPart - 116444736000000000ull) / 1e7;
}

/* ---- the earth ------------------------------------------------------------ */

/* X-Plane flies on a perfect sphere, MSFS (as far as known) on WGS84, both with the height on top. "model": the sphere of openfsd's
 * motion model at sea level, which no simulator has. */
enum { ON_XPLANE, ON_WGS84, ON_MODEL };
static int earth = ON_XPLANE;

/* metres along the meridian and along the parallel for a radian of angle */
static void radii(double lat, double alt_m, double *n, double *e)
{
    double w = 1 - 0.00669437999014 * pow(sin(lat * RAD), 2);
    *n = earth == ON_WGS84 ? 6378137.0 * (1 - 0.00669437999014) / pow(w, 1.5) + alt_m : earth == ON_XPLANE ? 6378145.0 + alt_m : EARTH;
    *e = (earth == ON_WGS84 ? 6378137.0 / sqrt(w) + alt_m : *n) * cos(lat * RAD);
}

/* ---- tracks -------------------------------------------------------------- */

typedef struct { double lat, lon, alt_m, hdg, pitch, bank, vn, ve, vu, p, q, r, gs; int ground; } state;
typedef struct { state *s; int n; double t0; } track;

/* "landingdeaf": the simulator never says how high the ground below others is */
static int is_landing(const char *profile) { return strncmp(profile, "landing", 7) == 0; }
static double ramp(double t, double from, double to) { return t <= from ? 0 : t >= to ? 1 : (t - from) / (to - from); }

/* What the aircraft wants at t: bank and flight path. The rest follows by integration. */
static void wants(const char *profile, double t, double *bank, double *vs, double *gs)
{
    *bank = 0; *vs = 0; *gs = 128.6; /* 250 kt */
    if (strcmp(profile, "flight") == 0) {
        double c = fmod(t, 120);
        /* 20 s straight; 3 degrees a second for 30 s; 20 s climb with 2000 ft/min; 20 s of rolling; straight */
        *bank = 34.5 * (ramp(c, 20, 24) - ramp(c, 50, 54));
        *vs = 10.16 * (ramp(c, 58, 61) - ramp(c, 76, 79));
        if (c > 84 && c < 104)
            *bank = 25 * sin((c - 84) / 20 * 4 * 2 * M_PI / 2);
    } else if (strcmp(profile, "even") == 0) {
        *bank = 34.5 * (ramp(t, 150, 154) - ramp(t, 176.7, 180.7)); /* west (280), then a turn to the north */
    } else if (strcmp(profile, "ground") == 0) {
        *gs = 7.7;
    } else if (is_landing(profile)) {
        /* 1200 ft up; from 60 s on down 3 degrees, 99.7 s long; on the ground; rolls out in 40 s */
        *vs = -3.669 * (ramp(t, 60, 63) - ramp(t, 160, 163));
        *gs = 70 * (1 - ramp(t, 166, 206)) + 0.01;
    }
}

static track make(const char *profile, double seconds, double lat, double lon, double alt_m, double hdg, double t0)
{
    track k;
    state s;
    double b1, b0, v1, g1, v0;
    int i;
    k.n = (int)(seconds / STEP) + 2;
    k.s = calloc((size_t)k.n, sizeof *k.s);
    k.t0 = t0;
    memset(&s, 0, sizeof s);
    s.lat = lat; s.lon = lon; s.alt_m = alt_m; s.hdg = hdg;
    s.ground = strcmp(profile, "ground") == 0;
    for (i = 0; i < k.n; i++) {
        double t = i * STEP, dhdg, dbank, dpitch, th, ph;
        wants(profile, t - STEP, &b0, &v0, &g1);
        wants(profile, t + STEP, &b1, &v1, &g1);
        dbank = (b1 - b0) / (2 * STEP);
        dpitch = (atan2(v1, g1) - atan2(v0, g1)) / RAD / (2 * STEP);
        wants(profile, t, &s.bank, &s.vu, &s.gs);
        if (is_landing(profile)) s.ground = t >= 163;
        s.pitch = atan2(s.vu, s.gs) / RAD + (s.ground ? 0 : 2);
        dhdg = 9.80665 * tan(s.bank * RAD) / s.gs / RAD;
        th = s.pitch * RAD; ph = s.bank * RAD;
        s.p = dbank - dhdg * sin(th);
        s.q = dpitch * cos(ph) + dhdg * cos(th) * sin(ph);
        s.r = -dpitch * sin(ph) + dhdg * cos(th) * cos(ph);
        s.vn = s.gs * cos(s.hdg * RAD);
        s.ve = s.gs * sin(s.hdg * RAD);
        k.s[i] = s;
        /* midpoint step */
        {
            double h = (s.hdg + dhdg * STEP / 2) * RAD;
            double n, e;
            radii(s.lat, s.alt_m, &n, &e);
            s.lat += s.gs * cos(h) * STEP / n / RAD;
            s.lon += s.gs * sin(h) * STEP / e / RAD;
            s.alt_m += s.vu * STEP;
            s.hdg = fmod(s.hdg + dhdg * STEP + 360, 360);
        }
    }
    return k;
}

static state at(const track *k, double unix_now)
{
    double x = (unix_now - k->t0) / STEP, f;
    int i;
    state a, b;
    if (x < 0) x = 0;
    if (x > k->n - 2) x = k->n - 2;
    i = (int)x;
    f = x - i;
    a = k->s[i];
    b = k->s[i + 1];
    a.lat += (b.lat - a.lat) * f;
    a.lon += (b.lon - a.lon) * f;
    a.alt_m += (b.alt_m - a.alt_m) * f;
    a.pitch += (b.pitch - a.pitch) * f;
    a.bank += (b.bank - a.bank) * f;
    a.hdg = fmod(a.hdg + remainder(b.hdg - a.hdg, 360) * f + 360, 360);
    return a;
}

/* ---- errors -------------------------------------------------------------- */

typedef struct {
    const char *what;
    FILE *csv;
    int n, skipped, jumps;
    double pos2, posmax, along2, cross2, cmax, alt2, altmax, hdg2, hdgmax, bank2, bankmax, pitchmax;
    double last, gapmax, first, step_worst;
    double le, ln; /* the last error, east and north */
} stats;

#define OUR_GROUND 74.0      /* the runway in swift's scenery, m */
static double lower = 18;    /* the other pilot has it this much lower, m; less than 0: higher */
/* Dublin. The two fly side by side, 1.5 nm apart. */
static void two_tracks(const char *profile, double seconds, double from, track *own, track *fly)
{
    int ground = strcmp(profile, "ground") == 0, landing = is_landing(profile);
    double alt = ground ? OUR_GROUND : landing ? OUR_GROUND + 2.5 + 3.669 * 100 : 1524;
    *own = make(profile, seconds + 60, 53.42, -6.27, alt, 280, from);
    *fly = make(profile, seconds + 60, 53.445, -6.27, landing ? alt - lower : alt, 280, from);
}

static void compare(stats *s, const state *t, double now, double lat, double lon, double alt_m, double hdg, double pitch, double bank)
{
    double n = (lat - t->lat) * RAD * EARTH, e = (lon - t->lon) * RAD * EARTH * cos(t->lat * RAD), pos = hypot(n, e);
    double along = n * cos(t->hdg * RAD) + e * sin(t->hdg * RAD), cross = -n * sin(t->hdg * RAD) + e * cos(t->hdg * RAD);
    double da = alt_m - t->alt_m, dh = remainder(hdg - t->hdg, 360), db = remainder(bank - t->bank, 360), dp = remainder(pitch - t->pitch, 360);
    if (s->csv)
        fprintf(s->csv, "%.4f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f\n", now, along, cross, da, dh, dp, db);
    if (s->n > 0) {
        double step = hypot(n - s->ln, e - s->le);
        if (now - s->last > s->gapmax) s->gapmax = now - s->last;
        if (step > s->step_worst) s->step_worst = step; /* how far the error jumped from one write to the next */
        if (step > 2) s->jumps++;
    } else {
        s->first = now;
    }
    s->ln = n; s->le = e; s->last = now; s->n++;
    s->pos2 += pos * pos; if (pos > s->posmax) s->posmax = pos;
    s->along2 += along; s->cross2 += cross * cross; if (fabs(cross) > s->cmax) s->cmax = fabs(cross);
    s->alt2 += da * da; if (fabs(da) > s->altmax) s->altmax = fabs(da);
    s->hdg2 += dh * dh; if (fabs(dh) > s->hdgmax) s->hdgmax = fabs(dh);
    s->bank2 += db * db; if (fabs(db) > s->bankmax) s->bankmax = fabs(db);
    if (fabs(dp) > s->pitchmax) s->pitchmax = fabs(dp);
}

static void report(const stats *s)
{
    double n = s->n > 0 ? s->n : 1;
    printf("%s: %d in %.1f s = %.1f a second, longest gap %.0f ms\n", s->what, s->n, s->last - s->first,
           s->n > 1 ? (s->n - 1) / (s->last - s->first) : 0, s->gapmax * 1000);
    printf("  position error rms %.2f m max %.2f m (along the track, mean %.2f m; across, rms %.2f m max %.2f m); altitude rms %.2f m max %.2f m\n",
           sqrt(s->pos2 / n), s->posmax, s->along2 / n, sqrt(s->cross2 / n), s->cmax, sqrt(s->alt2 / n), s->altmax);
    printf("  heading rms %.2f max %.2f deg; bank rms %.2f max %.2f deg; pitch max %.2f deg\n", sqrt(s->hdg2 / n), s->hdgmax,
           sqrt(s->bank2 / n), s->bankmax, s->pitchmax);
    printf("  from one to the next the error changed by at most %.2f m; more than 2 m: %d times\n", s->step_worst, s->jumps);
}

/* What both need to know of a run: simtest writes it, simc.c reads it. */
#define TRACK_FILE "C:\\openfsd-test\\swift\\sim\\track.txt"

#endif

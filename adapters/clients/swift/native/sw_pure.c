/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "sw_pure.h"

#include <math.h>
#include <string.h>

#define SW_PI 3.14159265358979323846
#define SW_RAD (SW_PI / 180.0)
#define SW_EARTH_M 6371008.8

int sw_feed_due(const sw_feed *f, int64_t now_ms, double distance_nm, int jumped, int *ahead_ms)
{
    int near = distance_nm < SW_NEAR_NM;
    int every = near ? SW_NEAR_EVERY_MS : SW_FAR_EVERY_MS;
    int64_t moment = now_ms + (near ? SW_NEAR_AHEAD_MS : SW_FAR_AHEAD_MS);
    if (f->last_ms != 0) {
        if (jumped) {
            /* right behind the last moment: the glide across the jump is as short as it can be */
            moment = f->last_moment_ms + SW_MIN_GAP_MS;
            if (moment < now_ms) moment = now_ms;
        } else {
            /* a little early is fine: the caller's timer is not exact. Going out of the near range, the last
             * moment handed over is close: do not let it pass before the next one. */
            if (now_ms - f->last_ms < every - 20 && f->last_moment_ms - now_ms >= SW_RESERVE_MS) return 0;
            /* just came near: the moments already handed over reach further than this one */
            if (moment < f->last_moment_ms + SW_MIN_GAP_MS) return 0;
        }
    }
    *ahead_ms = (int)(moment - now_ms);
    return 1;
}

void sw_feed_done(sw_feed *f, int64_t now_ms, int ahead_ms)
{
    f->last_ms = now_ms;
    f->last_moment_ms = now_ms + ahead_ms;
}

static double wrap180(double d)
{
    d = fmod(d + 180.0, 360.0);
    if (d < 0) d += 360.0;
    return d - 180.0;
}

static double wrap360(double d)
{
    d = fmod(d, 360.0);
    if (d < 0) d += 360.0;
    return d >= 360.0 ? 0.0 : d;
}

void sw_predict(const oa_pose *p, double dt, oa_pose *out)
{
    *out = *p;
    if (p->paused || dt <= 0) return;
    /* in a turn the path bends with the heading: the chord points half the turn ahead and is shorter
     * than the arc */
    double phi = p->bank * SW_RAD, theta = p->pitch * SW_RAD, q = p->pitch_rate, r = p->yaw_rate;
    double cost = fabs(cos(theta)) < 0.05 ? 0.05 : cos(theta);
    double hdg_rate = (q * sin(phi) + r * cos(phi)) / cost; /* degrees/s, from the body rates */
    double turn = hdg_rate * SW_RAD * dt, half = turn / 2;
    double chord = fabs(half) > 1e-6 ? sin(half) / half : 1.0;
    double c = cos(half), s = sin(half);
    double north = (p->vn * c - p->ve * s) * dt * chord, east = (p->ve * c + p->vn * s) * dt * chord;
    double coslat = cos(p->lat * SW_RAD);
    out->lat = p->lat + north / SW_EARTH_M / SW_RAD;
    if (out->lat > 90) out->lat = 90;
    if (out->lat < -90) out->lat = -90;
    if (coslat > 1e-6) out->lon = wrap180(p->lon + east / (SW_EARTH_M * coslat) / SW_RAD);
    out->alt_ft = p->alt_ft + p->vu * dt / 0.3048;
    out->heading = wrap360(p->heading + hdg_rate * dt);
    out->track = wrap360(p->track + hdg_rate * dt);
    out->pitch = p->pitch + (q * cos(phi) - r * sin(phi)) * dt;
    if (out->pitch > 90) out->pitch = 90;
    if (out->pitch < -90) out->pitch = -90;
    out->bank = wrap180(p->bank + (p->bank_rate + hdg_rate * sin(theta)) * dt);
}

void sw_own_velocity(const double v[3], const double body[3], oa_own *o)
{
    o->ve = v[0];
    o->vu = v[1];
    o->vn = v[2];
    o->pitch_rate = -body[0] / SW_RAD;
    o->bank_rate = -body[1] / SW_RAD;
    o->yaw_rate = body[2] / SW_RAD;
    o->have_velocity = 1;
}

int sw_gate_open(sw_gate *g, double now)
{
    const double every = 1000.0 / SW_OWN_HZ;
    unsigned oldest = g->n % SW_OWN_HZ;
    if (g->n != 0) {
        double last = g->taken[(g->n - 1) % SW_OWN_HZ];
        if (now < g->due - every / 4) return 0; /* a frame a little early is better than one frame late */
        if (now <= last || (g->n >= SW_OWN_HZ && now - g->taken[oldest] < 1000.0)) return 0;
    }
    g->due = g->n == 0 || now > g->due + every ? now + every : g->due + every;
    g->taken[g->n % SW_OWN_HZ] = now;
    g->n++;
    return 1;
}

double sw_distance_nm(double lat1, double lon1, double lat2, double lon2)
{
    double a = sin((lat2 - lat1) * SW_RAD / 2), b = sin((lon2 - lon1) * SW_RAD / 2);
    double h = a * a + cos(lat1 * SW_RAD) * cos(lat2 * SW_RAD) * b * b;
    if (h > 1) h = 1;
    return 2 * asin(sqrt(h)) * SW_EARTH_M / 1852.0;
}

uint32_t sw_channel_khz(uint32_t khz)
{
    uint32_t r = khz % 25;
    return r == 20 ? khz + 5 : khz;
}

uint32_t sw_sim_type(uint32_t flags)
{
    switch (flags) {
    case 1u << 0: return 9;    /* FSX */
    case 1u << 1: return 8;    /* FS2004 */
    case 1u << 2: return 15;   /* X-Plane; swift does not tell 11 from 12 */
    case 1u << 5: return 10;   /* MSFS 2020 */
    case 1u << 6: return 11;   /* MSFS 2024 */
    default: return 0;         /* P3D and FlightGear have no number of their own */
    }
}

static int digits(const char *s)
{
    int n = 0;
    for (; *s; s++, n++)
        if (*s < '0' || *s > '9') return 0;
    return n;
}

void sw_plan_altitude(const char *filed, int ifr, char *out, size_t cap)
{
    char s[16];
    size_t n = 0;
    out[0] = 0;
    for (const char *p = filed ? filed : ""; *p && n + 1 < sizeof s; p++)
        if (*p != ' ') s[n++] = *p;
    s[n] = 0;
    if (n == 0 || cap < n + 4) return;
    int nd = digits(s);
    if (nd == 0 || nd > 5) { /* already "FL240" or something for swift's parser */
        memcpy(out, s, n + 1);
        return;
    }
    int v = 0;
    for (const char *p = s; *p; p++) v = v * 10 + (*p - '0');
    /* up to three digits is a level; IFR plans are filed in feet as well */
    int level = v < 1000 ? v : v / 100;
    if (ifr || v >= 5000 || v < 1000) {
        out[0] = 'F';
        out[1] = 'L';
        out[2] = (char)('0' + level / 100 % 10);
        out[3] = (char)('0' + level / 10 % 10);
        out[4] = (char)('0' + level % 10);
        out[5] = 0;
    } else {
        memcpy(out, s, n);
        memcpy(out + n, "ft", 3);
    }
}

int sw_hhmm_minutes(const char *s)
{
    int n = s ? digits(s) : 0, v = 0;
    if (n < 1 || n > 4) return -1;
    for (; *s; s++) v = v * 10 + (*s - '0');
    return v / 100 > 23 || v % 100 > 59 ? -1 : v / 100 * 60 + v % 100;
}

int64_t sw_minutes_to_ms(int minutes, int64_t now_ms)
{
    const int64_t day = 86400000;
    int64_t t = now_ms - now_ms % day + (int64_t)minutes * 60000;
    if (t - now_ms > day / 2) t -= day;
    if (now_ms - t > day / 2) t += day;
    return t;
}

/* One character of s, or 0 bytes for something that is not UTF-8. */
static size_t utf8_len(const unsigned char *s)
{
    size_t n = s[0] < 0x80 ? 1 : s[0] >= 0xc2 && s[0] < 0xe0 ? 2 : (s[0] & 0xf0) == 0xe0 ? 3 : s[0] >= 0xf0 && s[0] < 0xf5 ? 4 : 0;
    for (size_t i = 1; i < n; i++)
        if ((s[i] & 0xc0) != 0x80) return 0;
    if (n == 3 && ((s[0] == 0xe0 && s[1] < 0xa0) || (s[0] == 0xed && s[1] > 0x9f))) return 0;
    if (n == 4 && ((s[0] == 0xf0 && s[1] < 0x90) || (s[0] == 0xf4 && s[1] > 0x8f))) return 0;
    return n;
}

/* Control characters, and the ones that reorder or hide text. */
static int unwanted(const unsigned char *s, size_t n)
{
    if (n == 1) return s[0] < 0x20 || s[0] == 0x7f;
    if (n == 2) return s[0] == 0xc2 && s[1] < 0xa0;
    if (n == 3 && s[0] == 0xe2 && s[1] == 0x80) return (s[2] >= 0x8b && s[2] <= 0x8f) || (s[2] >= 0xa8 && s[2] <= 0xae);
    if (n == 3 && s[0] == 0xe2 && s[1] == 0x81) return s[2] >= 0xa0 && s[2] <= 0xaf;
    return n == 3 && s[0] == 0xef && s[1] == 0xbb && s[2] == 0xbf;
}

void sw_clean_text(const char *in, size_t max_chars, char *out, size_t cap)
{
    const unsigned char *s = (const unsigned char *)(in ? in : "");
    size_t o = 0, chars = 0;
    while (*s && chars < max_chars) {
        size_t n = utf8_len(s);
        if (n == 0) { s++; continue; }
        if (!unwanted(s, n)) {
            if (o + n + 1 > cap) break;
            memcpy(out + o, s, n);
            o += n;
            chars++;
        }
        s += n;
    }
    if (cap) out[o] = 0;
}

size_t sw_utf16_to_utf8(const uint16_t *in, size_t n, char *out, size_t cap)
{
    size_t o = 0;
    if (cap == 0) return 0;
    for (size_t i = 0; i < n; i++) {
        uint32_t c = in[i];
        if (c >= 0xd800 && c < 0xdc00 && i + 1 < n && in[i + 1] >= 0xdc00 && in[i + 1] < 0xe000)
            c = 0x10000 + ((c - 0xd800) << 10) + (uint32_t)(in[++i] - 0xdc00);
        else if (c >= 0xd800 && c < 0xe000)
            c = 0xfffd;
        size_t k = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
        if (o + k + 1 > cap) break;
        if (k == 1) {
            out[o++] = (char)c;
            continue;
        }
        static const unsigned char lead[5] = { 0, 0, 0xc0, 0xe0, 0xf0 };
        out[o++] = (char)(lead[k] | c >> 6 * (k - 1));
        for (size_t j = k - 1; j-- > 0;) out[o++] = (char)(0x80 | (c >> 6 * j & 0x3f));
    }
    out[o] = 0;
    return o;
}

double sw_ground_shift(double alt_ft, double its_ground_ft, double our_ground_ft)
{
    double above = alt_ft - its_ground_ft, differ = our_ground_ft - its_ground_ft;
    double share = above <= 0 ? 1 : above >= 500 ? 0 : 1 - above / 500;
    return fabs(differ) <= 500 ? share * differ : 0;
}

double sw_ground_ease(double have, double want, double after_ms)
{
    return want + (have - want) * exp(-(after_ms > 0 ? after_ms : 0) / 700);
}

double sw_ground_sink(double have, double ground, double after_ms)
{
    double want = SW_SINK_FT * ground, most = have + SW_SINK_FPS * (after_ms > 0 ? after_ms : 0) / 1000;
    return want < most ? want : most;
}

double sw_ground_below(sw_ground_seen *seen, double answer_ft, double lat, double lon, double now_ms)
{
    if (isfinite(answer_ft)) {
        seen->have = 1;
        seen->ft = answer_ft;
        seen->lat = lat;
        seen->lon = lon;
        seen->ms = now_ms;
    } else if (seen->have && now_ms - seen->ms > 5000 && sw_distance_nm(lat, lon, seen->lat, seen->lon) > 0.27) {
        seen->have = 0;
    }
    return seen->have ? seen->ft : NAN;
}

/* ---- voice ---------------------------------------------------------------- */

#define CUSHION 2880             /* 60 ms: sound cards take their sound in pieces of some 10 ms */
#define CUSHION_STEP 960
#define GOOD 1500                /* frames without a gap, 30 s of voices: less is tried again */
#define SEEN 128                 /* frames, about 2.5 s */
#define PLENTY 3360              /* the buffer never fell below this: too much */
#define SCARCE 960               /* two pieces of a sound card */
#define FAR_TOO_MUCH 14400       /* 300 ms: the sound card stood still */

void sw_cushion_init(sw_cushion *c)
{
    memset(c, 0, sizeof *c);
    c->want = CUSHION;
}

void sw_cushion_begin(sw_cushion *c) { c->flowing = 0; }

int sw_cushion_next(sw_cushion *c, int buffered, int *len)
{
    int lead = 0;
    *len = SW_FRAME;
    if (++c->good == GOOD) {
        c->good = 0;
        if (c->want > CUSHION)
            c->want -= CUSHION_STEP;
    }
    if (buffered <= 0) {
        if (c->flowing) {
            c->dry++;
            c->good = 0;
            if (c->want < SW_CUSHION_MAX)
                c->want += CUSHION_STEP;
        }
        lead = c->want;
        c->seen = c->slip = 0;
    } else if (buffered > FAR_TOO_MUCH) {
        *len = 0;
        c->cut++;
        c->seen = c->slip = 0;
    } else {
        if (c->seen == 0 || buffered < c->least)
            c->least = buffered;
        if (++c->seen == SEEN) {
            c->slip = c->least > PLENTY ? -4 : c->least < SCARCE ? 4 : 0;
            c->seen = 0;
        }
        *len += c->slip;
    }
    c->flowing = 1;
    return lead;
}

void sw_stretch(const float *in, int n, float *out, int m)
{
    int i;
    if (n == m) {
        memcpy(out, in, (size_t)n * sizeof *in);
        return;
    }
    for (i = 0; i < m; i++) {
        double at = (double)i * (n - 1) / (m - 1);
        int k = (int)at;
        float part = (float)(at - k);
        out[i] = k + 1 < n ? in[k] + (in[k + 1] - in[k]) * part : in[n - 1];
    }
}

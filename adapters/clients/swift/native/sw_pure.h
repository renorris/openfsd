/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The parts of the swift glue that need neither swift nor Windows: the 30 Hz gate for the own aircraft, the slow
 * feed of swift's own lists, and value mapping. Tested on any computer (tests/test_pure.c). */
#ifndef SW_PURE_H
#define SW_PURE_H

#include <stddef.h>
#include <stdint.h>

#include "adapter/adapter.h"

/* What the simulator shows is oa_pose_now at the moment it is written (sw_sim.c). swift itself also wants
 * positions: for its lists, distances, time-outs, model matching and the elevation of the ground below an
 * aircraft. Its interpolator looks that up for the moment "time stamp + offset", so each of these slow positions
 * is predicted to a moment a little ahead and handed over for that moment. */
enum {
    SW_NEAR_NM = 15,           /* closer than this: SW_NEAR_*, else SW_FAR_* */
    SW_NEAR_EVERY_MS = 1000, SW_NEAR_AHEAD_MS = 1500,
    SW_FAR_EVERY_MS = 3000, SW_FAR_AHEAD_MS = 4000,
    SW_RESERVE_MS = 250,       /* always this much ahead */
    SW_MIN_GAP_MS = 40         /* moments of one aircraft are at least this far apart */
};

typedef struct {
    int64_t last_ms;           /* when the last one was handed over; 0: never */
    int64_t last_moment_ms;    /* the moment it was for */
} sw_feed;

/* 1 when a position is due now; *ahead_ms is how far ahead to predict and the offset to give. */
int sw_feed_due(const sw_feed *f, int64_t now_ms, double distance_nm, int jumped, int *ahead_ms);
void sw_feed_done(sw_feed *f, int64_t now_ms, int ahead_ms);

/* Where the aircraft will be dt seconds after p. */
void sw_predict(const oa_pose *p, double dt, oa_pose *out);
/* The velocities swift's simulator drivers hand over -> oa_own's. v: m/s east, up, north. body: rad/s about the
 * aircraft's own axes in Microsoft's signs, which swift uses for X-Plane too: pitch (nose down is positive), roll
 * (left wing down is positive), yaw (nose right is positive). */
void sw_own_velocity(const double v[3], const double body[3], oa_own *o);

/* At most 30 samples in any second, and as close to 30 as the simulator's frames allow. Times in ms, of a clock that
 * never goes back. */
#define SW_OWN_HZ 30
typedef struct {
    double due;                /* the next sample */
    double taken[SW_OWN_HZ];   /* when the last ones were taken */
    unsigned n;
} sw_gate;
int sw_gate_open(sw_gate *g, double now_ms);

double sw_distance_nm(double lat1, double lon1, double lat2, double lon2);

/* Frequencies in kHz: the full channel for one with the last digit cut off (118020 is 118025). */
uint32_t sw_channel_khz(uint32_t khz);

/* swift's simulator flags -> FSD simulator type. */
uint32_t sw_sim_type(uint32_t swift_flags);
/* A flight plan altitude as filed -> what swift's altitude parser reads ("FL240", "4500ft"). */
void sw_plan_altitude(const char *filed, int ifr, char *out, size_t cap);
/* "0930" / "930" -> minutes of the day, or -1. */
int sw_hhmm_minutes(const char *s);
/* The moment of that minute of the day which is nearest to now, in ms since the epoch. */
int64_t sw_minutes_to_ms(int minutes, int64_t now_ms);

/* Network text for display: valid UTF-8 only, no control characters, at most max characters. */
void sw_clean_text(const char *in, size_t max_chars, char *out, size_t cap);

size_t sw_utf16_to_utf8(const uint16_t *in, size_t n, char *out, size_t cap);

/* How far to lift an aircraft (feet) so that it is as high above our ground as it is above its own: fades out up to 500 ft.
 * 0 when the two differ so much that one of them must be wrong. */
double sw_ground_shift(double alt_ft, double its_ground_ft, double our_ground_ft);
double sw_ground_ease(double have, double want, double after_ms); /* it comes in over a second or so */

#define SW_SINK_FT 300 /* more than two sceneries differ by */

/* Our ground below another aircraft, feet. swift asks its simulator about once a second and may get no answer, or a late
 * one: the last one serves for 5 s, and as long as the aircraft is within 500 m of where it was given. */
typedef struct {
    int have;
    double ft, lat, lon, ms;
} sw_ground_seen;
/* answer_ft: what swift knows now, NAN for nothing. Returns NAN when nothing is known. */
double sw_ground_below(sw_ground_seen *seen, double answer_ft, double lat, double lon, double now_ms);

#endif

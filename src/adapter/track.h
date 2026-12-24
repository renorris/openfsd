/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The adapter library's motion: the client's simulator frames (oa_own) become
 * truths for the sender filter, and a received model becomes an oa_pose.
 * No I/O, no allocation; time is passed in. */
#ifndef OPENFSD_ADAPTER_TRACK_H
#define OPENFSD_ADAPTER_TRACK_H

#include <float.h>
#include <math.h>
#include <stdint.h>

#include "adapter/adapter.h"
#include "adapter/speed.h"
#include "v2/motion.h"

#define TRACK_HISTORY 32u

/* Neither infinite nor NaN. Not isfinite(): with some of mingw's headers that is
 * a macro that converts to float, and the compiler warns. */
static inline int track_finite(double v)
{
    return fabs(v) <= DBL_MAX;
}

typedef struct {
    uint64_t t;                 /* us */
    double lat, lon, alt_m;     /* degrees, metres */
    double pitch, bank, heading;
    double vn, ve, vu;          /* m/s, as the client gave them */
} track_frame;

typedef struct {
    track_frame h[TRACK_HISTORY]; /* ring; at: the next to write */
    unsigned n, at;
    v2_motion truth;            /* the newest, at truth.t0 (network ms) */
    int have, moving_known;     /* moving_known: its velocity is measured or derived */
    speed_fit speed;            /* corrects the simulator's speeds */
} track;

void track_init(track *t);
/* One simulator frame at now (us, any steady clock) and net_ms (network
 * time). 0 and *out set: kind FULL, every term filled in; what the client did
 * not measure is derived from the frames of the last fraction of a second. A
 * jump no aircraft makes is flagged as a teleport. -1: not usable (a value
 * that is not a number, a latitude beyond the poles). */
int track_feed(track *t, const oa_own *o, uint64_t now, uint32_t net_ms, v2_motion *out);
/* m carried forward to net_ms, as a truth of that moment. */
void track_carry(const v2_motion *m, uint32_t net_ms, v2_motion *out);
/* A controller's place: at rest on the ground. */
void track_still(double lat, double lon, v2_motion *out);

/* What m, converging by b, shows at net_us (network time in us; the model
 * works in ms, this interpolates between them). teleported and age_ms are the
 * caller's. */
void track_pose(const v2_motion *m, const v2_blend *b, uint64_t net_us, oa_pose *out);

/* A controller's: only lat and lon. */
void track_place(const v2_motion *m, oa_pose *out);

/* 7000 <-> 07000. -1: not four octal digits. */
int track_squawk_in(int32_t decimal, uint16_t *code);
int32_t track_squawk_out(uint16_t code);

#endif

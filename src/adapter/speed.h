/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The speeds a simulator gives, corrected to the way its aircraft moves.
 *
 * Others move the aircraft on by its speeds from one update to the next. The
 * speeds of a simulator are not quite those of its positions: it has another
 * earth than the motion model's sphere (up to 0.7 % off), its axes may be
 * those of a point some way off (turned and tilted by a degree or two), and
 * it may run slower than the clock, or at twice the rate. Others would see
 * the aircraft run ahead, drift aside or climb, and be pulled back by each
 * update.
 *
 * The positions are right, the speeds are only quicker. So this adds to the
 * speeds what the positions of the last seconds showed them to be off by:
 * along the track, to the right and up, each per metre flown, which stays
 * the same in a turn. It is the slope of a straight line through the last
 * seconds' frames, so the times they arrive at, a few ms early or late, do
 * not show.
 *
 * No I/O, no allocation; time is passed in. */
#ifndef OPENFSD_ADAPTER_SPEED_H
#define OPENFSD_ADAPTER_SPEED_H

#include <stdint.h>

typedef struct {
    uint64_t t;             /* us */
    double lat, lon, alt_m; /* degrees, metres */
    double vn, ve, vu;      /* m/s, the simulator's */
} speed_frame;

typedef struct {
    int have;               /* last is a frame to go on from */
    speed_frame last;
    /* Since the line began: the way flown by the speeds, and how far the
     * positions are off it: along, right, up. */
    double s, off[3];
    uint64_t since, good;   /* when it began; the last frame on it */
    /* The line: sums over its points, which fade. */
    double n, sum_s, sum_ss, sum_off[3], sum_so[3], sum_aa;
    double want[3];         /* its slopes */
    double now[3];          /* what is added: follows want */
} speed_fit;

void speed_init(speed_fit *f);
/* A frame of an aircraft that flies. */
void speed_feed(speed_fit *f, const speed_frame *x);
/* It does not: on the ground, paused, or without speeds. */
void speed_break(speed_fit *f);
/* The simulator's speeds, corrected. */
void speed_apply(const speed_fit *f, double *vn, double *ve, double *vu);

#endif

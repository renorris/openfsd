/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What to send the simulator plug-in so that the aircraft it draws is where
 * oa_pose_now says, at every frame. Pure arithmetic, no I/O: tests/follow_test.c.
 *
 * The plug-in moves an aircraft on every frame by the velocities of the last
 * update, plus a correction: half of the difference between the last update's
 * place and its own, per second. So it follows an update with a time constant
 * of 2 s. Sent the plain pose and velocities, every correction would glide in
 * over several seconds, on top of the blending openfsd's motion library has
 * already done.
 *
 * Everything the plug-in is told comes from here, so `follow` knows where its
 * aircraft must be by now, and picks velocities that bring it exactly onto the
 * pose at the time of the next update, its correction included. Whatever the
 * estimate gets wrong (frame times) fades by the plug-in's own rule. */
#ifndef XP_FOLLOW_H
#define XP_FOLLOW_H

typedef struct { double w, x, y, z; } f_quat;

typedef struct {
    int on;
    double t;                   /* s, of the last update */
    double lat, lon, alt_ft;    /* where the plug-in's aircraft is, estimated for t */
    f_quat q;
    double dlat, dlon, dalt;    /* its movement since: degrees/s, ft/s */
    double rp, ry, rr;          /* and turn, as it takes it: rad for one second */
    double below;               /* ft: the altitude that is sent is so far below the aircraft (ground.h). Set by the caller */
} follow;

typedef struct {                /* one moment of the true motion: degrees, feet, m/s; rates as in oa_pose: */
    double lat, lon, alt_ft, pitch, bank, heading;
    double vn, ve, vu, pitch_rate, bank_rate, yaw_rate; /* degrees/s about the aircraft's own axes */
} f_pose;

typedef struct {                /* m/s and rad/s in the plug-in's own scale and axes */
    double vx, vy, vz;          /* east, up, north */
    double rp, ry, rr;          /* nose up, right, right wing down */
} f_vel;

void follow_reset(follow *f);
/* Now is t (s); the next update comes after about `next` s. */
void follow_step(follow *f, double t, double next, const f_pose *p, f_vel *out);

/* For what goes out within a frame's time after the order to make the aircraft, the first right behind it. Until its first frame it does not move; then it
 * stands at the place of the last message, and from there on the velocities count. So `place` is where it is when that
 * frame comes: half a frame from now. What is left is half a frame's way at most,
 * and fades by the plug-in's own rule. */
void follow_start(follow *f, double t, double next, double frame, const f_pose *p, f_pose *place, f_vel *out);

/* p as it is s seconds later (or, below 0, was before). */
void follow_shift(f_pose *p, double s);

f_quat fq_euler(double yaw, double pitch, double roll);  /* rad */
void fq_angles(f_quat q, double *yaw, double *pitch, double *roll);
f_quat fq_mul(f_quat a, f_quat b);
f_quat fq_conj(f_quat a);
f_quat fq_pow(f_quat a, double t);   /* the same turn, t times as far, the short way */

/* The turn at these rates (rad/s, right wing down, nose up, nose right) for t s. */
f_quat fq_turn(double roll, double pitch, double yaw, double t);

#endif

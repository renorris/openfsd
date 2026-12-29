/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The motion of an aircraft in the simulator plug-in, as its source describes it: our own code for the
 * test stand-in. One update sets place, attitude and velocities; every frame moves the drawn aircraft. */
#ifndef XP_PLUGMODEL_H
#define XP_PLUGMODEL_H
#include "../../native/follow.h"
typedef struct {
    int seen, drawn;
    double tlat, tlon, talt, tpitch, tbank, thdg;   /* of the last update */
    double vx, vy, vz, rp, ry, rr;
    double lat, lon, alt, pitch, bank, hdg;         /* drawn */
    double elat, elon, ealt, ep, ey, er;            /* its correction, per second */
    double updated, correct_until;
} plug_ac;
void plug_update(plug_ac *a, double t, double lat, double lon, double alt_ft, double pitch, double bank, double hdg,
                 double vx, double vy, double vz, double rp, double ry, double rr);
void plug_frame(plug_ac *a, double t, double dt);
/* How the plug-in keeps an aircraft on the ground, whose height here is field_ft. Returns the altitude it is drawn at.
 * An offset to the local ground for those that say they are on it, that comes over 2 s and goes over 2 or 10; and
 * never below the ground. The same offset for aircraft that are told to be less than 100 ft high, but only with samples
 * over 2 s, on no steeper ground than 3 degrees. keep_s: how long it keeps them, 1.75 in 3.0.2, so that it never happens;
 * more than 2 for one where it does. */
typedef struct {
    double agl, off, target, size;
    int has_agl, ground, late;
    double keep_s, here;             /* here: the ground at its last frame */
    int usable, n;
    struct { double t, lat, lon, ft; } seen[512];
} plug_gnd;
void plug_ground_update(plug_gnd *g, const plug_ac *a, double t); /* right after plug_update; agl is set before it */
double plug_ground(plug_gnd *g, const plug_ac *a, double field_ft, double dt);
#endif

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* How the plug-in is brought to draw an aircraft near the ground as high above the ground here as it is above its own
 * (pure). High up it is drawn at its altitude; two simulators do not have a runway at the same altitude, though.
 *
 * Only the plug-in knows the terrain below others here: it asks X-Plane at every frame. So only it corrects the height:
 *   - it never draws an aircraft below the ground here;
 *   - it adds an offset, which it moves towards its target over 2 seconds, or over 10 back to none high up;
 *   - the target is the ground here less the altitude it was sent less the height it was sent, and for an aircraft "on the
 *     ground" the ground here less the altitude it was sent.
 * It is meant to have the first target for aircraft below 100 ft too. 4.0.0-beta.9 does, and only has to be told the height.
 * 3.0.2 never does: it wants samples of the ground over 2 s, and keeps them for 1.75 s.
 *
 * For 3.0.2 (PLUG_LOW_NEVER) an aircraft is "on the ground" from 150 ft on, and the altitude it is sent is that of
 * the ground below it there. The offset is then what the two grounds differ by. The aircraft stays as high as it is because
 * the plug-in moves it by the velocities, and follow.c makes them bring it to its true altitude, whatever altitude was
 * sent (follow.below). "On the ground" also puts the gear down, so that is only for those that have it down, and for
 * all from 30 ft on.
 *
 * The heights are of the reference point; what it is above the wheels comes off, or each would stand in the air. */
#ifndef XP_GROUND_H
#define XP_GROUND_H
enum { PLUG_LOW_NEVER = 0, PLUG_LOW_KNOWS = 1 }; /* 3.0.2; 4.0.0-beta.9 */
typedef struct {
    int down;        /* what the plug-in is told */
    int low;         /* PLUG_LOW_NEVER: it is sent the altitude of the ground, though it flies */
    int shown;       /* set by the caller once the plug-in has its first place, which is its true one: "on the ground" with
                      * that would draw it onto the ground, so it is not low before */
    double agl;      /* the height above ground it is told; 1000: high up */
    double below;    /* ft that the altitude it is sent is below the aircraft's */
    double stand;    /* how high its reference point is above the ground when it stands, ft; 0: not seen yet */
    double since;    /* low since */
} f_ground;
/* The plug-in makes it anew: not shown yet. What was seen of the aircraft stays. */
void ground_reset(f_ground *g);
/* on_ground, height (alt_ft - ground_alt_ft, when have) and the gear, of the pose. type: ICAO code, or "". Returns down. */
int ground_step(f_ground *g, int plug, double now, const char *type, int on_ground, int have, double height_ft, int gear);
#endif

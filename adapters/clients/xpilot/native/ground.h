/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* When the plug-in is told that an aircraft is on the ground (pure).
 *
 * Only the plug-in knows the terrain below others here, so only it corrects the height, and the glue never does:
 *   - it never draws an aircraft below the ground here;
 *   - from "on the ground" on it draws it onto the ground here, over 2 seconds.
 * Its correction in the air (below 100 ft) never starts in 3.0.2: it wants samples over 2 s and keeps them for 1.75 s.
 * So an aircraft landing on a field that is lower here would touch down in the air and then sink. Their height above
 * their own ground, which the network carries, tells when they will touch down: the plug-in hears it 2 s earlier.
 * Meanwhile the altitude it gets stands still: each change of it would start its 2 seconds again.
 *
 * Where the ground here is higher than there, an aircraft is on it seconds before its touchdown (5 s for 25 ft). That
 * is the plug-in's own rule, never below the ground, and cannot be shortened: it would have to be drawn in the ground.
 *
 * Only for something that flies on (faster than 30 kt: no hovering helicopter), and taken back at once when it does
 * not go on to the ground: it levels off, climbs away or floats for long. */
#ifndef XP_GROUND_H
#define XP_GROUND_H
typedef struct {
    int down;        /* what the plug-in is told */
    int early;       /* and it is before the touchdown */
    double agl;      /* the height above ground it is told: 0; 1000: it lets the aircraft rise over 10 s; 40: over 2 s */
    double stand;    /* how high its reference point is above the ground when it stands, ft; 0: not seen yet */
    double since;    /* when it was told so */
    double off_since;/* not on its way to the ground any more */
    double back;     /* taken back at */
    double hold;     /* the altitude while it is early */
    double more;     /* ft added to the altitude: what the hold left, going away */
    double fade;       /* ft/s: how fast `more` goes */
    double at;
} f_ground;
/* on_ground, altitude, height (alt_ft - ground_alt_ft, when have), ground speed and vertical speed in m/s of the pose;
 * altitude and vertical speed are changed to what the plug-in gets. type: ICAO code, or "". Returns down. */
int ground_step(f_ground *g, double now, const char *type, int on_ground, int have, double height_ft, double gs_kt,
                double *alt_ft, double *vu);
#endif

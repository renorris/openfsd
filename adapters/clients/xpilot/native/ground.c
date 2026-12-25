/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* See ground.h. */
#include "ground.h"

#include <math.h>
#include <string.h>

#define LEAD_S 2.05   /* how long the plug-in takes, and the way to it */
#define LOW_FT 30.0
#define FLOAT_FT 4.0   /* lower than this it may float */
#define FLOAT_S 8.0

/* Until it has been seen standing. A wrong guess only moves the moment. */
static double guess(const char *type)
{
    static const char *const big[] = {"A33", "A34", "A35", "A38", "B74", "B76", "B77", "B78", "MD1", "DC10", "IL9"};
    static const char *const small[] = {"C10", "C15", "C17", "C18", "C2", "P28", "PA", "DA", "SR", "BE3", "DR", "DV2", "GLID", "TB"};
    size_t i;
    for (i = 0; i < sizeof big / sizeof big[0]; i++)
        if (strncmp(type, big[i], strlen(big[i])) == 0)
            return 16;
    if (strcmp(type, "C17") == 0)
        return 16;
    for (i = 0; i < sizeof small / sizeof small[0]; i++)
        if (strncmp(type, small[i], strlen(small[i])) == 0)
            return 4;
    return 10;
}
static double toward0(double v, double by) { return v > by ? v - by : v < -by ? v + by : 0; }

int ground_step(f_ground *g, double now, const char *type, int on_ground, int have, double height_ft, double gs_kt,
                double *alt_ft, double *vu)
{
    double h, fps = *vu * 3.28084, dt = now - g->at;
    int was = g->down;
    if (!(dt > 0 && dt < 1))
        dt = 0;
    g->at = now;
    if (on_ground) {
        if (have && height_ft > 0.5 && height_ft < 30) /* a slope or an old value: take it slowly */
            g->stand += g->stand > 0 ? (height_ft - g->stand) * 0.02 : height_ft;
        if (!g->down) {
            g->since = have ? now : -1e9;
            g->hold = *alt_ft + g->more;
        }
        g->early = 0;
        if (now - g->since < LEAD_S + 0.5)
            g->more = g->hold - *alt_ft;
        else
            g->more = toward0(g->more, 0.1 * dt); /* the plug-in is through; slow enough that nobody sees it */
        *alt_ft += g->more;
        g->agl = 0;
        g->back = 0;
        return g->down = 1;
    }
    if (!have || (g->down && !g->early)) /* not known, or it took off */
        g->early = g->down = 0;
    else {
        h = height_ft - (g->stand > 0 ? g->stand : guess(type));
        if (!g->early) {
            if (gs_kt > 30 && fps < -0.5 && h < LOW_FT && h < -fps * LEAD_S) {
                g->early = 1;
                g->since = now;
                g->off_since = 0;
                g->hold = *alt_ft + g->more;
            }
        } else {
            int off = fps > 1 || gs_kt < 25 || h > LOW_FT || now - g->since > FLOAT_S || (h > FLOAT_FT && h > -fps * 2 * LEAD_S);
            if (!off)
                g->off_since = 0;
            else if (g->off_since <= 0)
                g->off_since = now;
            else if (now - g->off_since > 0.2) {
                g->early = 0;
                g->back = now;
            }
        }
        g->down = g->early;
    }
    if (g->early) {
        g->more = g->hold - *alt_ft;
        *vu = 0;
    } else {
        if (was) /* the plug-in lets go of the ground over 2 or 10 s; at the same pace nobody sees either */
            g->fade = fabs(g->more) / (g->back > 0 && now - g->back < 4 ? 2 : 10);
        g->more = toward0(g->more, g->fade * dt);
    }
    *alt_ft += g->more;
    g->agl = g->early ? 0 : g->back > 0 && now - g->back < 4 ? 40 : 1000;
    return g->down;
}

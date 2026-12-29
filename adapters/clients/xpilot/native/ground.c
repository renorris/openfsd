/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* See ground.h. */
#include "ground.h"

#include <string.h>

#define START_FT 150.0  /* 12 s before the touchdown: the offset is there long before it */
#define NO_GEAR_FT 30.0
#define MORE_FT 50.0    /* it climbs so much higher before it is given back */
#define FIRST_S 0.2     /* the altitude goes ahead of "on the ground": with the old one it would be drawn onto the ground */
#define HIGH_FT 1000.0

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
void ground_reset(f_ground *g)
{
    g->down = g->low = g->shown = 0;
    g->below = 0;
    g->agl = HIGH_FT;
}

int ground_step(f_ground *g, int plug, double now, const char *type, int on_ground, int have, double height_ft, int gear)
{
    double h, most = gear ? START_FT : NO_GEAR_FT;
    if (on_ground) {
        if (have && height_ft > 0.5 && height_ft < 30) /* a slope or an old value: take it slowly */
            g->stand += g->stand > 0 ? (height_ft - g->stand) * 0.02 : height_ft;
        g->agl = 0;
        g->below = 0;
        g->low = plug == PLUG_LOW_NEVER && have; /* taking off it is low from the first moment on */
        g->since = now - FIRST_S;
        return g->down = 1;
    }
    /* The ground there can be 3 s old, and so the height below zero. */
    h = have ? height_ft - (g->stand > 0 ? g->stand : guess(type)) : HIGH_FT;
    h = h > 0 ? h : 0;
    if (plug == PLUG_LOW_KNOWS) {
        g->agl = h;
        g->below = 0;
        return g->down = 0;
    }
    if (!have || !g->shown || h > most + (g->low ? MORE_FT : 0)) {
        g->low = 0;
    } else if (!g->low) {
        g->low = 1;
        g->since = now;
    }
    g->agl = g->low ? 0 : HIGH_FT;
    g->below = g->low ? h : 0;
    return g->down = g->low && now - g->since >= FIRST_S;
}

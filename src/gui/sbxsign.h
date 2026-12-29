/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The symbols of aeronautical charts, drawn by us: on the sweatbox's map
 * (sbxcanvas.h) and in the list of an aircraft's legs beside it, so that both
 * say the same thing in the same way. Each is filled with the colour of what is
 * behind it, so that lines end at its edge.
 *
 * Tests: with the map and the list, tests/gui/sbxui_fms.c.
 */
#ifndef OPENFSD_GUI_SBXSIGN_H
#define OPENFSD_GUI_SBXSIGN_H

#include "gui/nk.h"
#include "gui/sbxnav.h"

typedef struct {
    int sign;                /* SBN_SIGN_* (sbxnav.h) */
    float x, y, r;           /* its middle, and about half its size, units */
    float dir;               /* a runway, a hold, an arrow: degrees clockwise from up */
    float width;             /* of its lines */
    struct nk_color line, fill; /* fill.a == 0: only its lines */
} sgn;

void sgn_draw(struct nk_draw_list *l, const sgn *s);
/* In a window outside the map: it is drawn when the window is, so s has to stay as it is until then. */
void sgn_put(struct nk_command_buffer *cv, sgn *s);

#endif

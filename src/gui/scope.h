/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Which aircraft the traffic map asks the server for (docs/client.md "The
 * observer's view"): those in a circle, its centre and its radius. One rule:
 * the circle holds all that the map shows, at every moment, on the server
 * too. So it grows at once, to more than is needed, and gets smaller only
 * when the map has not been zoomed for a while.
 *
 * Radius (ATC_CONFIG) and centre (VIS_CENTER) are both reliable messages of
 * one ordered stream, so the server never has a new radius with an old
 * centre: larger, and then moved; or moved, and then smaller. The observer's
 * own position is no use for that: it goes by datagram, and a session that
 * nobody looks at may send one in about ten seconds. It follows all the same,
 * since servers of one network share their aircraft by it.
 *
 * Pure: time passed in, and everything goes out through the client core. */
#ifndef OPENFSD_GUI_SCOPE_H
#define OPENFSD_GUI_SCOPE_H

#include <stdint.h>

#include "client/client.h"
#include "gui/model.h"

#define GSC_MIN_NM 5.0
#define GSC_MAX_NM 1500.0 /* the server takes no more */

typedef struct {
    int asked; /* the server has a circle of ours */
    double lat, lon;
    uint32_t nm;
    uint64_t asked_at;
    double map_lat, map_lon, map_nm; /* the map in the last frame */
    uint64_t moved_at, zoomed_at;
    uint64_t own_at;
    int own_moved; /* the position is another one now, and no frame has said so */
} gscope;

/* A new session, or a resumed one: the server knows nothing of the map. */
void gscope_reset(gscope *s);
/* Once for each frame of a map that is online. */
void gscope_frame(gscope *s, v2c *c, const gm_view *v, uint64_t now);

#endif

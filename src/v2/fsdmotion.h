/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The seam between FSD positions (v2_fsd_position, v2/fsdmap.h) and the
 * motion contract (v2/motion.h): what the local FSD adapter and the legacy
 * edge use to turn @ ^ #SL #ST % into a motion "truth" for the sender filter,
 * and a received STATE back into an FSD position for a legacy client.
 *
 * PURE module: no I/O, no allocation, no mutable globals, no floating point.
 * Spec: docs/protocol-v2-motion.md, "FSD positions".
 */
#ifndef OPENFSD_V2_FSDMOTION_H
#define OPENFSD_V2_FSDMOTION_H

#include <stdint.h>

#include "v2/fsdmap.h"
#include "v2/motion.h"

/* Update *truth (the aircraft's previous truth, or zeroed) with what position
 * p carries, sampled at network time t0. Fields the packet does not carry are
 * left as they were: the discrete state except the transponder of @, and the
 * attitude rates of @. The result is a filter input (kind FULL, every term
 * set, clamped to the limits of v2/motion.h, accelerations zero since FSD
 * carries none).
 *   ^ #SL   velocities as sent; rotation rates converted from body rates to
 *           the change of pitch, bank and heading (v2_rates_from_body);
 *   @       ground speed along the heading, vertical speed zero;
 *   #ST     stopped: no velocity, no rates;
 *   %       an ATC position: STATIC, on the ground, altitude 0.
 * The on-ground flag is bit 1 of the PBH word. Returns 0, or -1 for an
 * unknown kind or a latitude beyond the poles (truth is then unchanged). */
int v2_motion_from_fsd(const v2_fsd_position *p, uint32_t t0, v2_motion *truth);

/* Render what model m shows at now as an FSD position of kind V2_POS_FAST,
 * V2_POS_SLOW, V2_POS_STOPPED or V2_POS_PILOT (the transponder from m's
 * discrete state; ground speed from the velocity; rotation rates as body
 * rates). The height above ground is not known: 0 on the ground, else the
 * altitude and at least 200 ft, so that nobody takes an aircraft in the air
 * for one near the ground. The nose gear angle, which v2 has not either, is
 * given as 0: FSD refuses ^ #SL #ST without it. Rating and pressure delta
 * are left 0 for the caller. Returns 0, or -1 for another kind. */
int v2_fsd_from_motion(const v2_motion *m, uint32_t now, int kind, v2_fsd_position *out);

/* The real height above ground of p (^ #SL #ST from v2_fsd_from_motion),
 * from the terrain below the aircraft. One that does not go with its
 * altitude changes nothing. */
void v2_fsd_set_ground(v2_fsd_position *p, int32_t ground_ft);

/* The terrain below the sender of p, feet: 1, or 0 if it is not low enough
 * for that (GROUND) or its height above ground cannot be right, or -1 if a
 * line of this kind does not say. */
int v2_fsd_ground(const v2_fsd_position *p, int32_t *ground_ft);

#endif

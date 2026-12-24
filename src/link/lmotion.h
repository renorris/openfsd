/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The link's two motion jobs (docs/link.md, "Positions"):
 *
 *   uplink    the client's fixed-rate FSD positions become filter truths:
 *             what FSD does not carry is derived from successive positions
 *             (vertical speed and turn rate from `@` alone, accelerations
 *             from successive `^`), on-ground from the AGL, and a jump no
 *             aircraft could make is flagged as a teleport;
 *   downlink  a received model becomes the FSD position lines a legacy
 *             client expects (`@`, `^`, `#SL`, `#ST`, `%`).
 *
 * Pure: no I/O, no allocation, no floating point. Time is network ms.
 */
#ifndef OPENFSD_LINK_LMOTION_H
#define OPENFSD_LINK_LMOTION_H

#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"
#include "v2/fsdmap.h"
#include "v2/motion.h"

/* A velocity position (^ #SL #ST) newer than this makes `@` update only the
 * transponder: the velocity packets carry true altitude and velocities,
 * while `@` may carry indicated altitude (vPilot on MSFS). */
#define LNK_VEL_FRESH_MS 7000u
/* On the ground when the AGL is at most this (ft x 100) and the vertical
 * speed small: xPilot and vPilot leave the PBH on-ground bit clear. */
#define LNK_GROUND_AGL_E2 1000
#define LNK_GROUND_VS_CMS 200

typedef struct {
    v2_motion truth;   /* the newest truth, at truth.t0 */
    uint8_t have, have_vel, have_slow;
    uint32_t vel_ms;   /* when the newest ^ #SL #ST arrived */
    uint32_t slow_ms;  /* when the newest @ arrived */
    int32_t slow_alt;  /* its altitude (cm) and heading, for derivation */
    uint16_t slow_hdg;
} lnk_up;

void lnk_up_init(lnk_up *u);
/* One FSD position from the client at network time now. 0 and *out set to
 * the truth for the sender filter (kind FULL, every term set), or -1 if the
 * position is unusable. */
int lnk_up_feed(lnk_up *u, const v2_fsd_position *p, uint32_t now, v2_motion *out);
/* The truth carried forward to now (for a filter pass between positions). */
void lnk_up_now(const lnk_up *u, uint32_t now, v2_motion *out);

/* What an ATC position line needs beyond the model. */
typedef struct {
    uint8_t facility;
    uint16_t range_nm;
    uint8_t nfreq;
    uint32_t freq_khz[V2_MAX_FREQS];
} lnk_atc;

/* Append the FSD line of kind (V2_POS_PILOT, _FAST, _SLOW, _STOPPED, _ATC)
 * for model m at now, named name, to out. For _SLOW a model at rest
 * becomes _STOPPED. 0, or -1 (nothing appended). */
int lnk_down_line(buf *out, slice name, const v2_motion *m, uint32_t now, int kind, int rating, const lnk_atc *atc,
                  int32_t pdelta_ft);
/* 1 if m shows an aircraft at rest at now (STATIC, or under 0.5 kt). */
int lnk_at_rest(const v2_motion *m, uint32_t now);

#endif

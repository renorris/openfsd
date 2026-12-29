/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Where the sweatbox's map draws an aircraft, frame by frame. Its AIRCRAFT record comes once a second and has the motion the
 * network's STATEs have: the same model (v2/motion.h) carries it from there, turning and banking as it did, and the same blend
 * joins the next one. PURE: no I/O, no clock, no memory of its own; the caller keeps the poses. */
#ifndef OPENFSD_GUI_SBXPOSE_H
#define OPENFSD_GUI_SBXPOSE_H

#include "sweatbox/apt.h"
#include "v2/motion.h"
#include "v2/sweatbox.h"

typedef struct {
    uint64_t id;
    /* what is drawn */
    sbx_pt at;
    double dir, track;       /* true */
    double alt_ft, gs_kt;
    double bank, pitch;      /* degrees, right wing down, nose up; 0 from an older server */
    double age;              /* seconds flown since it was where its record says */
    /* how that comes about */
    int told;                /* 1: from its motion; 0: an older server's record, without one */
    v2_motion m;
    v2_blend blend;
    uint32_t came;           /* when that was heard of, network time */
    /* an older server's */
    int32_t lat_e7, lon_e7, rec_alt;
    uint32_t rec_hdg;
    double off_lat, off_lon, off_dir, off_alt; /* still to be made good */
} sbp_pose;

typedef struct {
    double dt;               /* seconds since the frame before */
    uint32_t net_ms;         /* the network's time now */
    double magvar;           /* of the airport, west positive */
    int paused;              /* the session is */
} sbp_frame;

/* The pose of the aircraft a in this frame, from the one before (was; NULL: it is new). 1: it moves. */
int sbp_step(sbp_pose *p, const sbp_pose *was, const v2_sbx_aircraft *a, const sbp_frame *f);

#endif

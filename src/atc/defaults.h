/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Operating defaults for facility automation and display refreshes. */
#ifndef OPENFSD_ATC_DEFAULTS_H
#define OPENFSD_ATC_DEFAULTS_H

#define NAS_STARS_SCAN_US 1000000ull      /* one update of the fused display */
#define NAS_ERAM_SWEEP_US 12000000ull     /* one radar sweep */
#define NAS_ERAM_HIST 5                   /* history entries kept per target */
#define NAS_TOWER_SWEEP_US 1000000ull     /* surface radar update */
#define NAS_CAB_RANGE_NM 20.0             /* tower cab: beyond the 10-15 SM cloud ring the client draws */
#define NAS_COORD_ACK_LIFE_MS 180000u     /* an acknowledgement (a release) lasts 3 minutes */
#define NAS_COORD_WARN_MS 60000u          /* the warning comes a minute before it ends */
#define NAS_COORD_RECALL_MS 10000u        /* RECALL shows 10 s */
#define NAS_PASS_MS 1000
#define NAS_CA_CLEAR_PASSES 2
#define NAS_DEPART_NM 3.0                 /* a departure is airborne this close to its airport */
#define NAS_PLAN_KEEP_MS 600000           /* a remote plan whose aircraft is gone is forgotten after */
#define NAS_CID_HOLD_MS 300000u           /* a computer id outlives its plan this long */

#endif

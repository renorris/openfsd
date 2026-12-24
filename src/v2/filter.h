/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 motion contract, sender and server side: demand, tiers, the sender
 * filter (when to send and which model), the server's validator and the
 * per-tier forwarding decision.
 *
 * PURE module: no I/O, no allocation, no mutable globals, no floating point.
 * Every function takes its state from the caller. Units are those of
 * v2/motion.h; the spec is docs/protocol-v2-motion.md.
 */
#ifndef OPENFSD_V2_FILTER_H
#define OPENFSD_V2_FILTER_H

#include <stdint.h>

#include "v2/motion.h"

/* ---- tiers and demand -------------------------------------------------------- */

typedef enum {
    V2_TIER_A = 0, /* nearest observer < 0.5 nm */
    V2_TIER_B,     /* 0.5 - 2 nm */
    V2_TIER_C,     /* 2 - 5 nm */
    V2_TIER_D,     /* 5 - 15 nm */
    V2_TIER_E,     /* 15 - 50 nm */
    V2_TIER_NOBODY,/* nobody within 50 nm (server only: interest, datafeed) */
    V2_TIER_ATC,   /* a scope; parameters from the scope (v2_demand_atc) */
    V2_TIER_CUSTOM,/* anything else the server configures */
    V2_TIER_COUNT
} v2_tier;

/* Outer boundary of tiers A..E in cm (0.5, 2, 5, 15, 50 nm). */
#define V2_NM_CM 185200u
extern const uint32_t V2_TIER_EDGE_CM[5];
/* Moving to a farther tier needs the distance to exceed the boundary by 10%. */
#define V2_TIER_HYST_PCT 10u
/* Closing traffic is promoted one tier if it would cross in this time. */
#define V2_TIER_LEAD_MS 10000u

/* Tiers A-C: the attitude budget is the angle that moves a point 10 m from
 * the reference point (a wingtip of a 20 m span) by the position budget. */
#define V2_ATT_LEVER_CM 1000u
#define V2_RAD_ANG16 10430u /* 16-bit angle units per radian (65536 / 2 pi) */

/* v2_demand.flags */
#define V2_DF_HEADING_ONLY 0x01u /* attitude budget applies to heading only */
#define V2_DF_ALL 0x01u

/* What precision a sender owes one destination (§ demand). */
typedef struct {
    uint8_t tier;          /* v2_tier */
    uint8_t flags;         /* V2_DF_* */
    uint16_t seq;          /* demand sequence number: newer replaces older */
    uint32_t ceiling_mhz;  /* rate ceiling in 1/1000 Hz (30 Hz = 30000); >= 1 */
    uint32_t pos_cm;       /* position error budget, cm; >= 1 */
    uint32_t att;          /* attitude error budget, 16-bit angle units; 0 = none */
    uint32_t onset_rate;   /* onset threshold for yaw/roll/pitch rate, rate units; 0 = off */
    uint32_t onset_acc;    /* onset threshold for accelerations, cm/s^2; 0 = off */
    uint32_t refresh_ms;   /* send at least this often even if nothing changes */
} v2_demand;

/* Limits a decoded demand must respect. */
#define V2_CEILING_MAX_MHZ 60000u
#define V2_POS_BUDGET_MAX_CM 10000000u
#define V2_REFRESH_MIN_MS 1000u
#define V2_REFRESH_MAX_MS 600000u
int v2_demand_valid(const v2_demand *d);

/* Default demand of a distance tier (A..E, NOBODY). Tier A's position budget
 * is 2 mrad of the nearest observer's distance, between 15 cm and 1 m. Other
 * tiers ignore dist_cm. Unknown tiers give tier A. */
void v2_demand_default(int tier, uint32_t dist_cm, v2_demand *d);
/* Demand of an ATC scope: its ceiling, half its display resolution (at
 * least 10 m) and its sweep as the refresh. No attitude, no onset. */
void v2_demand_atc(uint32_t ceiling_mhz, uint32_t resolution_cm, uint32_t sweep_ms, v2_demand *d);
/* The tighter of two demands, field by field (into *a). */
void v2_demand_merge(v2_demand *a, const v2_demand *b);
/* 1 if b differs from a enough to be sent: any field except pos_cm, or
 * pos_cm by more than 20% (tier A budgets move with distance). */
int v2_demand_changed(const v2_demand *a, const v2_demand *b);

/* Tier of the nearest observer at 3D distance dist_cm, closing at
 * closing_cms (> 0: approaching), given the tier in force (V2_TIER_NOBODY
 * when none). Closer tiers apply at once; farther ones only beyond the
 * boundary plus 10%; closing traffic is promoted one tier when it would
 * cross the next boundary within 10 s. */
int v2_tier_select(uint32_t dist_cm, int32_t closing_cms, int current);

/* ---- sender filter --------------------------------------------------------- */

/* Sender-wide parameters (defaults: v2_filter_params_default). */
typedef struct {
    int32_t yaw_deadband;      /* rate units; below it a model has no yaw (0.5 deg/s) */
    int32_t rate_deadband;     /* rate units; roll and pitch rates (1 deg/s) */
    int32_t acc_deadband;      /* cm/s^2; accelerations (0.2 m/s^2) */
    int32_t still_enter_cms;   /* ground speed under which STATIC may start (0.3 kt) */
    int32_t still_exit_cms;    /* ground speed over which STATIC ends (0.5 kt) */
    uint32_t still_ms;         /* stillness needed before STATIC (1 s) */
    uint32_t creep_cm;         /* drift from the frozen point that ends STATIC (0.2 m, or the
                                * position budget if smaller) */
    uint32_t static_refresh_ms;/* refresh while STATIC (30 s) */
    uint32_t lookahead_ms;     /* lookahead trigger horizon (100 ms) */
    uint32_t trigger_pct;      /* divergence/lookahead fire at this % of the budgets */
    uint32_t teleport_hold_ms; /* teleport flag stays on this long from when it was first sent (2 s), and for at
                                * least two updates */
} v2_filter_params;

void v2_filter_params_default(v2_filter_params *p);

/* Trigger reasons (bit set returned by v2_filter_step). */
#define V2_TRIG_FIRST 0x01u     /* nothing sent yet */
#define V2_TRIG_DISCRETE 0x02u  /* discrete state, on-ground, pause or teleport */
#define V2_TRIG_ONSET 0x04u     /* rates or accelerations differ from the model's */
#define V2_TRIG_DIVERGE 0x08u   /* position or attitude error over budget */
#define V2_TRIG_LOOKAHEAD 0x10u /* error 100 ms ahead over budget */
#define V2_TRIG_REFRESH 0x20u   /* refresh interval passed */
#define V2_TRIG_STATIC 0x40u    /* entering or leaving STATIC */

/* Sender tokens: 1 token = 10^6; sending needs 0.8 token, costs 1 token, and
 * at most 1 token is stored. The server's validator stores 2 (burst 2), so a
 * sender following this rule is never dropped for rate. */
#define V2_TOKEN 1000000
#define V2_SEND_MIN_TOKENS 800000

/* One filter per destination (the edge, each P2P peer group). */
typedef struct {
    v2_filter_params p;
    v2_demand d;
    v2_motion last;          /* exactly what the destination is predicting */
    v2_motion got;           /* the newest state known to have arrived there */
    uint32_t last_send;      /* network time of the last commit */
    uint32_t tok_t;          /* token bucket */
    int64_t tokens;
    unsigned pending;        /* reasons waiting for a slot */
    uint8_t have_last, tok_init, is_static, still_run, prev_valid, teleport_on;
    uint8_t have_sent, have_got; /* last (kept after a loss), got */
    uint32_t still_since, prev_t, prev_err, prev_att, teleport_t;
} v2_filter;

/* Start a filter with tier A's demand (what a sender uses until told). */
void v2_filter_init(v2_filter *f, const v2_filter_params *p);
void v2_filter_set_demand(v2_filter *f, const v2_demand *d);

/* Evaluate one simulator frame. `truth` is the measured state at truth->t0
 * (the frame's network time), with every term filled in (kind ignored):
 * velocity, yaw/roll/pitch rate, along-track and vertical acceleration,
 * flags (on ground, paused, teleport) and discrete state.
 * Returns 0 (send nothing) or the trigger reasons; then *out is the state to
 * send, with the simplest model that fits. The caller sets out->seq, sends
 * it, and calls v2_filter_commit; until it does, the next step fires again.
 *
 * What the validator would refuse as a jump gets the teleport flag, whether
 * truth has it or not. */
unsigned v2_filter_step(v2_filter *f, const v2_motion *truth, v2_motion *out);
/* Record that `sent` went to this destination. */
void v2_filter_commit(v2_filter *f, const v2_motion *sent);
/* The newest state sent was lost, or may have been: the next frame sends the
 * current one in full. A teleport flag it had is owed again. */
void v2_filter_lost(v2_filter *f);
/* The destination may know another place from before this filter began: what is
 * sent next has the teleport flag. */
void v2_filter_elsewhere(v2_filter *f);
/* A state sent earlier arrived. Not needed, but with it the jump check knows
 * where the destination is after updates were lost. */
void v2_filter_arrived(v2_filter *f, const v2_motion *got);

/* ---- server: validation ------------------------------------------------------ */

typedef enum {
    V2_VAL_ACCEPT = 0,
    V2_VAL_STALE,  /* not newer than the last accepted: dropped silently */
    V2_VAL_RATE,   /* over the rate ceiling: dropped */
    V2_VAL_RANGE,  /* a value out of range or not canonical */
    V2_VAL_TIME,   /* t0 more than 100 ms ahead or 2 s behind */
    V2_VAL_JUMP    /* moved further than physics allows, without the teleport flag */
} v2_val_result;

#define V2_T0_AHEAD_MS 100
#define V2_T0_BEHIND_MS 2000
#define V2_JUMP_BASE_CM 20000         /* 200 m */
#define V2_JUMP_ACC_CMS2 3000         /* 30 m/s^2 of unpredicted acceleration */
#define V2_JUMP_MAX_CM 5000000        /* 50 km */
#define V2_STRIKE 1000
#define V2_STRIKE_LIMIT 20000         /* net strikes (decaying 1/s) before disconnect */
#define V2_CEILING_GRACE_MS 2000      /* a lowered ceiling applies after this */

typedef struct {
    v2_motion last;
    uint32_t ceiling_mhz, old_ceiling_mhz, ceiling_t;
    uint32_t tok_t;    /* t0 the token bucket was last filled to */
    uint32_t strike_t; /* receive time strikes were last decayed to */
    int64_t tokens, strikes;
    uint8_t have_last, tok_init;
} v2_validator;

/* Is m further from what last predicts than physics allows? (V2_VAL_JUMP,
 * unless m has the teleport flag.) */
int v2_jumped(const v2_motion *last, const v2_motion *m);

void v2_validator_init(v2_validator *v, uint32_t ceiling_mhz);
/* A new ceiling; a lower one takes effect after V2_CEILING_GRACE_MS. */
void v2_validator_set_ceiling(v2_validator *v, uint32_t ceiling_mhz, uint32_t now);
/* Check one update received at `now`. On V2_VAL_ACCEPT it becomes the model
 * the server keeps. *disconnect is set to 1 when rejected updates are
 * persistent (more than 20 strikes net, decaying one per second). */
v2_val_result v2_validate(v2_validator *v, const v2_motion *m, uint32_t now, int *disconnect);

/* ---- server: per-tier forwarding ------------------------------------------- */

/* Does the incoming update `in` need to go to a tier whose observers are
 * predicting `view` (NULL: nothing yet), last forwarded at view_ms? Returns
 * the reasons (V2_TRIG_*) or 0. DIVERGE compares the two models over the
 * tier's refresh interval (at 0, 1, 2, 4, ... s after in->t0), so a change
 * that only shows later (a turn starting) is forwarded now. */
unsigned v2_forward_check(const v2_motion *view, uint32_t view_ms, const v2_motion *in, const v2_demand *d,
                          uint32_t now);

#endif

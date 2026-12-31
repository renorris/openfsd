/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 motion contract: canonical quantized motion state and the one normative
 * extrapolation function, model(now).
 *
 * PURE module: no I/O, no allocation, no mutable globals, no floating point
 * and no libm. Every platform computes bit-identical results; the
 * conformance vectors in tests/fixtures/v2/motion/ pin them. The spec is
 * docs/protocol-v2-motion.md; this header names every unit.
 *
 * Units (all integers):
 *   time        ms of network time, uint32, wraps every 49.7 days; compare
 *               with v2_time_diff, never with < or -.
 *   latitude    32-bit binary angle offset from the south pole, the format of
 *               the FSD registry: (lat_deg + 90) * 2^32 / 360, 0 .. 2^31.
 *   longitude   32-bit binary angle, lon_deg * 2^32 / 360 modulo 2^32.
 *               One unit is 360/2^32 degrees, about 9.3 mm on the ground.
 *   altitude    cm above mean sea level, int32 (the wire carries 24 bits).
 *   attitude    16-bit binary angles (2^16 per turn, 0.0055 deg): heading is
 *               true, clockwise from north; pitch positive nose up; bank
 *               positive right wing down. All three wrap.
 *   velocity    cm/s, world frame: north, east, up.
 *   rates       "rate units" of 2^-19 turn/s (1/8 attitude unit per second,
 *               about 0.000687 deg/s): yaw (about the vertical), roll, pitch.
 *   accel       cm/s^2: along-track (horizontal, along the ground velocity, or
 *               along the heading below 1 m/s) and vertical.
 */
#ifndef OPENFSD_V2_MOTION_H
#define OPENFSD_V2_MOTION_H

#include <stddef.h>
#include <stdint.h>

/* ---- constants ------------------------------------------------------------- */

#define V2_LAT_MAX 0x80000000u           /* north pole; south pole is 0 */
#define V2_LAT_EQUATOR 0x40000000u
#define V2_EARTH_CIRC_CM 4003017359LL    /* 2 * pi * 6371 km, the registry's sphere */

#define V2_ALT_MIN (-150000)             /* -1,500 m */
#define V2_ALT_MAX 8388607               /* 2^23 - 1 cm: the 24-bit wire field */
#define V2_VEL_H_MAX 120000              /* |north|, |east| <= 1,200 m/s */
#define V2_VEL_V_MAX 50000               /* |up| <= 500 m/s */
#define V2_RATE_MAX 1048576              /* |rate| <= 2^20 units = 720 deg/s */
#define V2_ACC_MAX 10000                 /* |accel| <= 100 m/s^2 */
#define V2_XPDR_CODE_MAX 07777           /* four octal digits */
#define V2_FLAPS_MAX 100

/* Model horizons (ms after t0). */
#define V2_HORIZON_MS 300000             /* the model freezes after 5 minutes */
#define V2_YAW_HOLD_MS 180000            /* TURN/FULL yaw rate acts for 3 minutes */
#define V2_HIGH_ORDER_MS 1000            /* FULL accelerations and roll/pitch rates: 1 s */

/* Rate units per degree per second is 2^19 / 360. */
#define V2_RATE_PER_DEG(d) ((int32_t)((d) * 524288 / 360))
/* 16-bit angle units per degree is 2^16 / 360. */
#define V2_ANG16_PER_DEG(d) ((uint32_t)((d) * 65536 / 360))

typedef enum {
    V2_MODEL_STATIC = 0, /* nothing moves; velocities exactly zero */
    V2_MODEL_LINEAR = 1, /* + velocity north/east/up */
    V2_MODEL_TURN = 2,   /* + yaw rate: velocity and heading rotate together */
    V2_MODEL_FULL = 3    /* + along-track and vertical accel, roll and pitch rate */
} v2_model_kind;

/* v2_motion.flags */
#define V2_MF_ON_GROUND 0x01u /* receivers place it on their terrain; vertical ignored */
#define V2_MF_PAUSED 0x02u    /* simulator paused; only with STATIC */
#define V2_MF_TELEPORT 0x04u  /* slewed or moved: receivers snap, never blend */
#define V2_MF_ALL 0x07u

/* v2_discrete.lights */
#define V2_LIGHT_NAV 0x01u
#define V2_LIGHT_BEACON 0x02u
#define V2_LIGHT_STROBE 0x04u
#define V2_LIGHT_LANDING 0x08u
#define V2_LIGHT_TAXI 0x10u
#define V2_LIGHT_LOGO 0x20u
#define V2_LIGHT_WING 0x40u
#define V2_LIGHT_OTHER 0x80u

/* v2_discrete.config */
#define V2_CFG_GEAR_DOWN 0x01u
#define V2_CFG_SPOILERS 0x02u  /* speed brakes / spoilers deployed */
#define V2_CFG_REVERSERS 0x04u /* thrust reversers deployed */
#define V2_CFG_ALL 0x07u

/* v2_discrete.xpdr_mode */
#define V2_XPDR_STANDBY 0u /* off or standby */
#define V2_XPDR_MODE_C 1u
#define V2_XPDR_IDENT 2u   /* mode C, ident pressed */
#define V2_XPDR_MODE_MAX 2u

/* Discrete state: a change is a send trigger of its own (§ triggers). */
typedef struct {
    uint8_t lights;     /* V2_LIGHT_* */
    uint8_t config;     /* V2_CFG_* */
    uint8_t flaps;      /* 0..100 percent of full travel */
    uint8_t engines;    /* bit i set: engine i+1 running (up to 8) */
    uint16_t xpdr_code; /* 0..07777: four octal digits, 3 bits each */
    uint8_t xpdr_mode;  /* V2_XPDR_* */
} v2_discrete;

/* One motion update: the state at t0 plus the terms its model uses. Terms a
 * kind does not use are zero in a canonical state (v2_motion_canon). */
typedef struct {
    uint32_t t0;      /* network time of the simulator frame sampled, ms */
    uint16_t seq;     /* per-aircraft sequence number (serial arithmetic) */
    uint8_t kind;     /* v2_model_kind */
    uint8_t flags;    /* V2_MF_* */
    uint32_t lat, lon;
    int32_t alt;      /* cm */
    uint16_t hdg;
    int16_t pitch, bank;
    int32_t vn, ve, vu;                       /* cm/s; LINEAR and up */
    int32_t yaw_rate;                         /* rate units; TURN and FULL */
    int32_t acc_along, acc_vert;              /* cm/s^2; FULL */
    int32_t roll_rate, pitch_rate;            /* rate units; FULL */
    v2_discrete disc;
} v2_motion;

/* What a model shows at one instant. */
typedef struct {
    uint32_t lat, lon;
    int32_t alt;
    uint16_t hdg;
    int16_t pitch, bank;
    int32_t vn, ve, vu;
} v2_pose;

/* The rates a model is applying at one instant (zero once expired). */
typedef struct {
    int32_t yaw, roll, pitch;      /* rate units */
    int32_t acc_along, acc_vert;   /* cm/s^2 */
} v2_rates;

/* ---- arithmetic helpers (exported for tests and the other v2 modules) ----- */

/* a - b as a signed difference in [-2^31, 2^31): wraparound-safe ordering. */
int32_t v2_time_diff(uint32_t a, uint32_t b);
/* Serial-number comparison of 16-bit sequence numbers: a - b in [-32768, 32767]. */
int32_t v2_seq_diff(uint16_t a, uint16_t b);
/* Q30 sine and cosine of a 32-bit binary angle (table plus linear interpolation). */
int32_t v2_sin(uint32_t angle);
int32_t v2_cos(uint32_t angle);
/* floor(sqrt(x)). */
uint64_t v2_isqrt(uint64_t x);
/* a / b rounded half away from zero; b > 0. */
int64_t v2_rdiv(int64_t a, int64_t b);
/* Wrapped differences: (int16)(a - b), (int32)(a - b). */
int32_t v2_ang16_diff(uint16_t a, uint16_t b);
int64_t v2_lon_diff(uint32_t a, uint32_t b);

/* ---- state ------------------------------------------------------------------ */

/* 1 if every field is in range and the state is canonical (unused terms zero,
 * paused only with STATIC, flags known); 0 otherwise. */
int v2_motion_valid(const v2_motion *m);
/* Make a state canonical: clamp to the limits above, zero the terms its kind
 * does not use, zero vertical terms on the ground, force STATIC when paused. */
void v2_motion_canon(v2_motion *m);
int v2_discrete_eq(const v2_discrete *a, const v2_discrete *b);

/* ---- the normative model ------------------------------------------------------- */

/* model(now): evaluate m at network time now. Defined for every input (out of
 * range terms are clamped first); now before t0 shows the state at t0. */
void v2_model(const v2_motion *m, uint32_t now, v2_pose *out);
/* The rates m applies at now. */
void v2_model_rates(const v2_motion *m, uint32_t now, v2_rates *out);
/* The pose of a state itself (model at t0). */
void v2_pose_of(const v2_motion *m, v2_pose *out);

/* ---- body rates ------------------------------------------------------------------ */

/* Simulators and FSD measure rotation about the aircraft's own axes (body
 * rates): roll about the longitudinal axis (+ right), pitch about the
 * lateral axis (+ nose up), yaw about the vertical axis (+ nose right). The
 * model uses the change of the angles bank, pitch and heading instead; in a
 * level turn, for one, only the heading changes while the aircraft turns
 * about its lateral and vertical axes. These convert in place, for an
 * aircraft at this pitch and bank. v2_rates carries either kind in roll,
 * pitch and yaw (other members are left alone); results are clamped to
 * V2_RATE_MAX.
 * The heading of an aircraft near the vertical is undefined, so above
 * V2_PITCH_FULL_DEG of pitch the heading rate fades to 0 at 90 degrees
 * instead of growing without bound. */
#define V2_PITCH_FULL_DEG 80
void v2_rates_from_body(int16_t pitch, int16_t bank, v2_rates *r);
void v2_rates_to_body(int16_t pitch, int16_t bank, v2_rates *r);

/* ---- distances and errors ----------------------------------------------------- */

/* Offset of b from a in cm (north, east, up), on the local tangent plane at
 * the mid latitude; each component saturates at +/-2^30 cm. */
void v2_offset_cm(const v2_pose *a, const v2_pose *b, int64_t *dn, int64_t *de, int64_t *du);
/* 3D distance in cm (horizontal only if ignore_vertical), saturating at
 * 2^32 - 1. Accurate to ~0.1% up to a few hundred km. */
uint32_t v2_dist_cm(const v2_pose *a, const v2_pose *b, int ignore_vertical);
/* Largest attitude difference in 16-bit angle units (0..32768); only heading
 * if heading_only. */
uint32_t v2_att_err(const v2_pose *a, const v2_pose *b, int heading_only);
/* Move a pose by an offset in cm (inverse of v2_offset_cm for small offsets). */
void v2_pose_shift(v2_pose *p, int64_t dn, int64_t de, int64_t du);

/* ---- receiver convergence ------------------------------------------------------ */

#define V2_SNAP_CM 5000          /* errors above 50 m snap */
#define V2_BLEND_MIN_MS 100
#define V2_BLEND_MAX_MS 300
/* After a time without news that everybody had together (the server was away):
 * offsets up to here are eased in, over seconds. */
#define V2_SOFT_CM 500000        /* 5 km */
#define V2_SOFT_MIN_MS 1000
#define V2_SOFT_MAX_MS 12000

/* A receiver shows model(now) of the newest state plus an offset that decays
 * linearly to zero over the blend time, so a correction never jumps. */
typedef struct {
    uint32_t start;    /* network time the blend started */
    uint32_t dur_ms;   /* 0: no blend (snapped) */
    int64_t dn, de, du;          /* cm: shown minus new model, at start */
    int32_t dhdg, dpitch, dbank; /* 16-bit angle units, same */
    uint8_t soft;                /* by v2_blend_soft: the next states do not cut it short */
} v2_blend;

/* Start converging from what is shown now (`shown`) to the new state m.
 * Jumps the observer cannot notice are taken at once: dur_ms = 0 when the
 * position offset is at most quiet_cm and the attitude offset at most
 * quiet_att (16-bit units; the receiver's own budgets for this aircraft).
 * It also snaps when m carries the teleport flag or the position offset
 * exceeds V2_SNAP_CM; otherwise the blend lasts 100 ms plus 200 ms scaled by
 * the offset up to 50 m. b is the one in force until now, zeroed if there was
 * none. */
void v2_blend_start(v2_blend *b, const v2_pose *shown, const v2_motion *m, uint32_t now, uint32_t quiet_cm,
                    uint32_t quiet_att);
/* The same for the first state after such a time: the aircraft did not stand
 * still meanwhile, so it is a little beside where it was shown. It gets there
 * over so many seconds that nobody sees it move sideways: at a fifth of its
 * own speed. The states that follow go on with what is left of that. */
void v2_blend_soft(v2_blend *b, const v2_pose *shown, const v2_motion *m, uint32_t now);
/* What to show at now: model(m, now) plus the decayed offset. */
void v2_blend_pose(const v2_blend *b, const v2_motion *m, uint32_t now, v2_pose *out);

#endif

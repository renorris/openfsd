/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The aircraft configuration (lights, gear, flaps, spoilers, engines) as FSD
 * pilot clients exchange it, JSON in client queries of kind ACC, and as v2
 * carries it, the discrete part of an aircraft's motion state.
 *
 * PURE module: no I/O, no globals, no allocation. The format is in
 * docs/protocol.md ("ACC"), the rules of the server that translates in
 * docs/protocol-v2.md ("Aircraft configuration").
 *
 * The JSON comes from other people's programs: at most V2_ACC_JSON_MAX bytes
 * and V2_ACC_TOKENS values; one known field of the wrong type and nothing of
 * it counts. Fields nobody knows are skipped. */
#ifndef OPENFSD_V2_ACCONFIG_H
#define OPENFSD_V2_ACCONFIG_H

#include <stdint.h>

#include "core/buf.h"
#include "core/slice.h"
#include "v2/motion.h"

#define V2_ACC_JSON_MAX 2048u /* a full configuration is about 400 */
#define V2_ACC_TOKENS 128     /* names count too: a full one of eight engines has about 80 */
#define V2_ACC_WRITE_MAX 512u /* room v2_acc_write needs at most */

typedef struct {
    uint8_t lights;    /* V2_LIGHT_* */
    uint8_t gear_down;
    uint8_t spoilers;
    uint8_t flaps;     /* 0..100 */
    uint8_t engines;   /* bit i: engine i+1 runs */
    uint8_t reversing; /* bit i: engine i+1 has its reverser deployed */
    uint8_t on_ground; /* written; read, but no reader here uses it: positions say it too */
} v2_acc;

enum {
    V2_ACC_NOTHING = 0, /* JSON, but neither of the following */
    V2_ACC_REQUEST = 1, /* {"request":"full"}: send me yours, all of it */
    V2_ACC_CHANGE = 2,  /* what changed; the rest stays */
    V2_ACC_FULL = 3     /* all of it */
};

/* Read one ACC payload. A configuration is applied to *a (a full one starts
 * from no lights and no engines: what it leaves out is off). Returns V2_ACC_*,
 * or -1 if it is malformed or too big; *a is then unchanged. */
int v2_acc_read(slice json, v2_acc *a);

/* Write a as an ACC payload: all of it (was NULL), or what differs from was.
 * Lights and engines are always written whole, because some clients take a
 * part of them for all of them. Returns 1, or 0 if nothing differs. */
int v2_acc_write(buf *b, const v2_acc *a, const v2_acc *was);

/* The configuration in a motion state, and back into its discrete part
 * (transponder untouched). v2 has one bit for all thrust reversers. */
void v2_acc_from_motion(const v2_motion *m, v2_acc *a);
void v2_acc_to_discrete(const v2_acc *a, v2_discrete *d);

#endif

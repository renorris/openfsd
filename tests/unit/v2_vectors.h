/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Reading the v2 motion conformance vectors (the .tsv files in tests/fixtures/v2/motion/).
 *
 * Every line is tab-separated: a label, then decimal integers. A motion
 * state is 18 columns in this order (docs/protocol-v2-motion.md,
 * "Conformance vectors"):
 *   t0 seq kind flags lat lon alt hdg pitch bank vn ve vu
 *   yaw_rate acc_along acc_vert roll_rate pitch_rate
 * and a discrete block 6 columns: lights config flaps engines xpdr_code xpdr_mode.
 */
#ifndef OPENFSD_TEST_V2_VECTORS_H
#define OPENFSD_TEST_V2_VECTORS_H

#include <string.h>

#include "core/slice.h"
#include "v2/motion.h"

#define V2_VEC_MOTION_COLS 18
#define V2_VEC_DISC_COLS 6
/* model.tsv: motion, now, then the expected pose (9 columns). */
#define V2_VEC_MODEL_COLS (V2_VEC_MOTION_COLS + 1 + 9)

/* Parse the integer columns after the label. Returns how many, or -1. */
static inline int v2_vec_fields(const char *line, int64_t *out, int max)
{
    slice rest = slice_cstr(line);
    int n = 0, first = 1;
    while (rest.n && (rest.p[rest.n - 1] == '\n' || rest.p[rest.n - 1] == '\r'))
        rest.n--;
    while (rest.n > 0 || first) {
        const char *t = memchr(rest.p, '\t', rest.n);
        slice f = slice_make(rest.p, t ? (size_t)(t - rest.p) : rest.n);
        rest = slice_drop(rest, t ? f.n + 1u : f.n);
        if (first) {
            first = 0;
            if (t == NULL)
                return 0;
            continue;
        }
        if (n >= max || slice_to_i64(f, &out[n]) != 0)
            return -1;
        n++;
        if (t == NULL)
            break;
    }
    return n;
}

static inline void v2_vec_motion(const int64_t *f, v2_motion *m)
{
    memset(m, 0, sizeof *m);
    m->t0 = (uint32_t)f[0];
    m->seq = (uint16_t)f[1];
    m->kind = (uint8_t)f[2];
    m->flags = (uint8_t)f[3];
    m->lat = (uint32_t)f[4];
    m->lon = (uint32_t)f[5];
    m->alt = (int32_t)f[6];
    m->hdg = (uint16_t)f[7];
    m->pitch = (int16_t)f[8];
    m->bank = (int16_t)f[9];
    m->vn = (int32_t)f[10];
    m->ve = (int32_t)f[11];
    m->vu = (int32_t)f[12];
    m->yaw_rate = (int32_t)f[13];
    m->acc_along = (int32_t)f[14];
    m->acc_vert = (int32_t)f[15];
    m->roll_rate = (int32_t)f[16];
    m->pitch_rate = (int32_t)f[17];
}

static inline void v2_vec_disc(const int64_t *f, v2_discrete *d)
{
    d->lights = (uint8_t)f[0];
    d->config = (uint8_t)f[1];
    d->flaps = (uint8_t)f[2];
    d->engines = (uint8_t)f[3];
    d->xpdr_code = (uint16_t)f[4];
    d->xpdr_mode = (uint8_t)f[5];
}

#endif

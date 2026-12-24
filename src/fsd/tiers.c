/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Fast-position tiers: which distance tiers get each `^` line, and the
 * --fsd-tiers setting. See internal.h for the rule. */
#include <math.h>
#include <string.h>

#include "fsd/internal.h"

/* |a - b| in degrees, the short way round. */
static double angle_diff(double a, double b)
{
    double d = fmod(fabs(a - b), 360.0);
    return d > 180.0 ? 360.0 - d : d;
}

static int differs(const tier_state *st, const tier_sample *smp)
{
    double dx = smp->vx - st->vx, dy = smp->vy - st->vy, dz = smp->vz - st->vz;
    /* NaN compares false everywhere: such a line counts as different. */
    if (!(angle_diff(smp->heading, st->heading) <= TIER_HEADING_DEG) ||
        !(angle_diff(smp->pitch, st->pitch) <= TIER_PITCH_DEG) ||
        !(angle_diff(smp->bank, st->bank) <= TIER_BANK_DEG))
        return 1;
    if (!(dx * dx + dy * dy + dz * dz <= TIER_VEL_MPS * TIER_VEL_MPS))
        return 1;
    return smp->on_ground != st->on_ground;
}

/* floor(t / iv) for t possibly negative (it is not, with a monotonic
 * clock, but the rule should not depend on it). */
static long long slot_of(long long t, long long iv)
{
    long long q = t / iv;
    return (t % iv != 0 && t < 0) ? q - 1 : q;
}

unsigned tier_mask(const fsd_tier *tiers, size_t n, tier_state *st, long long now_ms, uint32_t phase_ms,
                   const tier_sample *smp)
{
    unsigned all, mask = 0;
    size_t k;
    if (n == 0)
        return 0;
    if (n > FSD_MAX_TIERS)
        n = FSD_MAX_TIERS;
    all = (1u << n) - 1u;
    if (!st->valid || differs(st, smp)) {
        mask = all;
    } else {
        long long t = now_ms + (long long)phase_ms, p = st->prev_ms + (long long)phase_ms;
        for (k = 0; k < n; k++) {
            long long iv = tiers[k].interval_ms;
            if (iv <= 0 || slot_of(t, iv) != slot_of(p, iv))
                mask |= 1u << k;
        }
        if (mask != 0) {
            unsigned top = mask; /* fill every bit below the highest */
            top |= top >> 1;
            top |= top >> 2;
            top |= top >> 4;
            mask = top;
        }
    }
    if (mask == all) {
        st->heading = smp->heading;
        st->pitch = smp->pitch;
        st->bank = smp->bank;
        st->vx = smp->vx;
        st->vy = smp->vy;
        st->vz = smp->vz;
        st->on_ground = smp->on_ground;
    }
    st->valid = 1;
    st->prev_ms = now_ms;
    return mask;
}

/* ---- --fsd-tiers ----------------------------------------------------------- */

int fsd_tiers_parse(const char *spec, fsd_tier *out, size_t *n)
{
    fsd_tier t[FSD_MAX_TIERS];
    size_t k = 0;
    const char *p, *end;
    if (strcmp(spec, "off") == 0 || strcmp(spec, "0") == 0) {
        *n = 0;
        return 0;
    }
    if (strcmp(spec, "default") == 0 || strcmp(spec, "on") == 0)
        spec = FSD_TIERS_DEFAULT;
    for (p = spec;; p = end + 1) {
        const char *colon;
        slice d, iv;
        end = strchr(p, ',');
        if (end == NULL)
            end = p + strlen(p);
        colon = memchr(p, ':', (size_t)(end - p));
        if (colon == NULL || k == FSD_MAX_TIERS)
            return -1;
        d = slice_make(p, (size_t)(colon - p));
        iv = slice_make(colon + 1, (size_t)(end - colon - 1));
        if (slice_to_int(iv, 0, 60000, &t[k].interval_ms) != 0)
            return -1;
        if (k > 0 && t[k].interval_ms < t[k - 1].interval_ms)
            return -1;
        if (slice_eq_cstr(d, "*")) {
            t[k++].max_nm = 0;
            if (*end != '\0')
                return -1; /* "*" ends the list */
            break;
        }
        if (slice_to_double(d, &t[k].max_nm) != 0 || !(t[k].max_nm > 0.0 && t[k].max_nm <= 1000.0) ||
            (k > 0 && !(t[k].max_nm > t[k - 1].max_nm)))
            return -1;
        k++;
        if (*end == '\0')
            return -1; /* no "*" */
    }
    memcpy(out, t, k * sizeof *t);
    *n = k;
    return 0;
}

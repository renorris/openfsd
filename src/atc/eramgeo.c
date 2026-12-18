/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* ERAM geometry (eramgeo.h). */
#include "atc/eramgeo.h"

#include <math.h>
#include <string.h>

#include "atc/starsgeo.h"

#define PI 3.14159265358979323846
#define RAD (PI / 180.0)

uint32_t nas_eram_level(uint32_t previous, uint32_t assigned, int has_alt, int feet)
{
    int64_t distance = (int64_t)feet - (int64_t)assigned;
    if (previous == assigned || (has_alt && distance >= -200 && distance <= 200))
        return assigned;
    return 0;
}

/* ---- conflict alert -------------------------------------------------------------------------- */

void nas_eca_band(const nas_eca_ac *a, int t, double *lo, double *hi)
{
    double alt0 = (double)a->alt_ft, db = (double)a->db_alt_ft, alt;
    if (a->vs_fpm > -NAS_ECA_LEVEL_FPM && a->vs_fpm < NAS_ECA_LEVEL_FPM) {
        /* level: it may start towards its data block altitude now */
        if (a->db_alt_ft > 0 && db < alt0) {
            *lo = db;
            *hi = alt0;
        } else if (a->db_alt_ft > 0 && db > alt0) {
            *lo = alt0;
            *hi = db;
        } else {
            *lo = *hi = alt0;
        }
        return;
    }
    alt = alt0 + (double)a->vs_fpm * (double)t / 60.0;
    if (a->db_alt_ft > 0 && a->vs_fpm > 0 && db > alt0 && alt > db)
        alt = db; /* levels off at its data block altitude */
    if (a->db_alt_ft > 0 && a->vs_fpm < 0 && db < alt0 && alt < db)
        alt = db;
    *lo = *hi = alt;
}

int nas_eca_conflict(const nas_eca_ac *a, const nas_eca_ac *b, double lateral_nm, int lookahead_s)
{
    double kx = cos((a->lat + b->lat) * 0.5 * RAD);
    double dx = (b->lon - a->lon) * 60.0 * kx, dy = (b->lat - a->lat) * 60.0;
    double vax = a->gs_kt * sin(a->trk_deg * RAD) / 3600.0, vay = a->gs_kt * cos(a->trk_deg * RAD) / 3600.0;
    double vbx = b->gs_kt * sin(b->trk_deg * RAD) / 3600.0, vby = b->gs_kt * cos(b->trk_deg * RAD) / 3600.0;
    double rvx = vbx - vax, rvy = vby - vay, l2 = lateral_nm * lateral_nm;
    int t;
    if (dx > 180.0 * 60.0 * kx)
        dx -= 360.0 * 60.0 * kx;
    else if (dx < -180.0 * 60.0 * kx)
        dx += 360.0 * 60.0 * kx;
    for (t = 0; t <= lookahead_s; t++) {
        double x = dx + rvx * t, y = dy + rvy * t, alo, ahi, blo, bhi, gap;
        if (x * x + y * y >= l2)
            continue;
        nas_eca_band(a, t, &alo, &ahi);
        nas_eca_band(b, t, &blo, &bhi);
        gap = blo - ahi > alo - bhi ? blo - ahi : alo - bhi;
        if (gap < (double)NAS_ECA_VERTICAL_FT)
            return 1;
    }
    return 0;
}

int nas_eram_reduced(const nas_asr *sites, size_t n, double lat, double lon, int alt_ft)
{
    size_t i;
    if (alt_ft > NAS_ECA_REDUCED_CEIL_FT)
        return 0;
    if (n == 0)
        return 1;
    for (i = 0; i < n; i++)
        if ((sites[i].ceiling_ft <= 0 || alt_ft <= sites[i].ceiling_ft) &&
            nas_geo_nm(sites[i].loc.lat, sites[i].loc.lon, lat, lon) <= (double)sites[i].range_nm)
            return 1;
    return 0;
}

int nas_eram_symbol(int squawking, int ident, int correlated, int code_decimal, int alt_ft, int ca_floor_ft,
                    int reduced)
{
    if (!squawking)
        return correlated ? NAS_ESYM_CORR_PRIMARY : NAS_ESYM_PRIMARY;
    if (ident)
        return NAS_ESYM_IDENT;
    if (correlated)
        return reduced ? NAS_ESYM_REDUCED : NAS_ESYM_CORR_BEACON;
    if (alt_ft > ca_floor_ft)
        return NAS_ESYM_MCI;
    return code_decimal == 1200 ? NAS_ESYM_VFR : NAS_ESYM_BEACON;
}

/* ---- readouts -------------------------------------------------------------------------------- */

/* v with one decimal ("12.4"). */
static void one_dec(char *out, size_t cap, double v)
{
    long long t = (long long)floor(v * 10.0 + 0.5);
    char a[24], b[4];
    (void)nas_dec(a, sizeof a, t / 10, 0);
    (void)nas_dec(b, sizeof b, t % 10, 0);
    nas_cat(out, cap, a, ".", b, (const char *)NULL);
}

void nas_eram_range_text(double brg, int is_true, double nm, int gs_kt, char *out, size_t cap)
{
    char b[8], r[24], g[12], t[24];
    int ib = (int)floor(brg + 0.5) % 360;
    if (ib == 0)
        ib = 360;
    (void)nas_dec(b, sizeof b, ib, 3);
    one_dec(r, sizeof r, nm);
    if (gs_kt <= 0) {
        nas_cat(out, cap, "BRG ", b, is_true ? "T" : "", " RNG ", r, (const char *)NULL);
        return;
    }
    (void)nas_dec(g, sizeof g, gs_kt, 0);
    one_dec(t, sizeof t, nm / (double)gs_kt * 60.0);
    nas_cat(out, cap, "BRG ", b, is_true ? "T" : "", " RNG ", r, " GS ", g, " TIME ", t, (const char *)NULL);
}

void nas_eram_speed_text(double nm, double seconds, int gs_kt, char *out, size_t cap)
{
    char s[12], d[12];
    int need = seconds > 0.0 ? (int)floor(nm / (seconds / 3600.0) + 0.5) : 0, diff = need - gs_kt;
    if (need > 9999)
        need = 9999;
    (void)nas_dec(s, sizeof s, need, 0);
    (void)nas_dec(d, sizeof d, diff < 0 ? -diff : diff, 0);
    nas_cat(out, cap, "SPD ", s, " ", diff < 0 ? "-" : "+", d, (const char *)NULL);
}

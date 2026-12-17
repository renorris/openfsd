/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The World Magnetic Model's main field (magvar.h): Schmidt semi-normalised
 * spherical harmonics to degree 12, geodetic coordinates on WGS 84. */
#include "atc/magvar.h"

#include <math.h>

#define MAXORD 12
#define EPOCH 2025.0
#define LAST 2030.0
#define PI 3.14159265358979323846

/* n, m, g, h (nT), and their yearly change (nT/year). */
static const double COEF[90][6] = {
    {1, 0, -29351.8, 0.0, 12.0, 0.0},
    {1, 1, -1410.8, 4545.4, 9.7, -21.5},
    {2, 0, -2556.6, 0.0, -11.6, 0.0},
    {2, 1, 2951.1, -3133.6, -5.2, -27.7},
    {2, 2, 1649.3, -815.1, -8.0, -12.1},
    {3, 0, 1361.0, 0.0, -1.3, 0.0},
    {3, 1, -2404.1, -56.6, -4.2, 4.0},
    {3, 2, 1243.8, 237.5, 0.4, -0.3},
    {3, 3, 453.6, -549.5, -15.6, -4.1},
    {4, 0, 895.0, 0.0, -1.6, 0.0},
    {4, 1, 799.5, 278.6, -2.4, -1.1},
    {4, 2, 55.7, -133.9, -6.0, 4.1},
    {4, 3, -281.1, 212.0, 5.6, 1.6},
    {4, 4, 12.1, -375.6, -7.0, -4.4},
    {5, 0, -233.2, 0.0, 0.6, 0.0},
    {5, 1, 368.9, 45.4, 1.4, -0.5},
    {5, 2, 187.2, 220.2, 0.0, 2.2},
    {5, 3, -138.7, -122.9, 0.6, 0.4},
    {5, 4, -142.0, 43.0, 2.2, 1.7},
    {5, 5, 20.9, 106.1, 0.9, 1.9},
    {6, 0, 64.4, 0.0, -0.2, 0.0},
    {6, 1, 63.8, -18.4, -0.4, 0.3},
    {6, 2, 76.9, 16.8, 0.9, -1.6},
    {6, 3, -115.7, 48.8, 1.2, -0.4},
    {6, 4, -40.9, -59.8, -0.9, 0.9},
    {6, 5, 14.9, 10.9, 0.3, 0.7},
    {6, 6, -60.7, 72.7, 0.9, 0.9},
    {7, 0, 79.5, 0.0, -0.0, 0.0},
    {7, 1, -77.0, -48.9, -0.1, 0.6},
    {7, 2, -8.8, -14.4, -0.1, 0.5},
    {7, 3, 59.3, -1.0, 0.5, -0.8},
    {7, 4, 15.8, 23.4, -0.1, 0.0},
    {7, 5, 2.5, -7.4, -0.8, -1.0},
    {7, 6, -11.1, -25.1, -0.8, 0.6},
    {7, 7, 14.2, -2.3, 0.8, -0.2},
    {8, 0, 23.2, 0.0, -0.1, 0.0},
    {8, 1, 10.8, 7.1, 0.2, -0.2},
    {8, 2, -17.5, -12.6, 0.0, 0.5},
    {8, 3, 2.0, 11.4, 0.5, -0.4},
    {8, 4, -21.7, -9.7, -0.1, 0.4},
    {8, 5, 16.9, 12.7, 0.3, -0.5},
    {8, 6, 15.0, 0.7, 0.2, -0.6},
    {8, 7, -16.8, -5.2, -0.0, 0.3},
    {8, 8, 0.9, 3.9, 0.2, 0.2},
    {9, 0, 4.6, 0.0, -0.0, 0.0},
    {9, 1, 7.8, -24.8, -0.1, -0.3},
    {9, 2, 3.0, 12.2, 0.1, 0.3},
    {9, 3, -0.2, 8.3, 0.3, -0.3},
    {9, 4, -2.5, -3.3, -0.3, 0.3},
    {9, 5, -13.1, -5.2, 0.0, 0.2},
    {9, 6, 2.4, 7.2, 0.3, -0.1},
    {9, 7, 8.6, -0.6, -0.1, -0.2},
    {9, 8, -8.7, 0.8, 0.1, 0.4},
    {9, 9, -12.9, 10.0, -0.1, 0.1},
    {10, 0, -1.3, 0.0, 0.1, 0.0},
    {10, 1, -6.4, 3.3, 0.0, 0.0},
    {10, 2, 0.2, 0.0, 0.1, -0.0},
    {10, 3, 2.0, 2.4, 0.1, -0.2},
    {10, 4, -1.0, 5.3, -0.0, 0.1},
    {10, 5, -0.6, -9.1, -0.3, -0.1},
    {10, 6, -0.9, 0.4, 0.0, 0.1},
    {10, 7, 1.5, -4.2, -0.1, 0.0},
    {10, 8, 0.9, -3.8, -0.1, -0.1},
    {10, 9, -2.7, 0.9, -0.0, 0.2},
    {10, 10, -3.9, -9.1, -0.0, -0.0},
    {11, 0, 2.9, 0.0, 0.0, 0.0},
    {11, 1, -1.5, 0.0, -0.0, -0.0},
    {11, 2, -2.5, 2.9, 0.0, 0.1},
    {11, 3, 2.4, -0.6, 0.0, -0.0},
    {11, 4, -0.6, 0.2, 0.0, 0.1},
    {11, 5, -0.1, 0.5, -0.1, -0.0},
    {11, 6, -0.6, -0.3, 0.0, -0.0},
    {11, 7, -0.1, -1.2, -0.0, 0.1},
    {11, 8, 1.1, -1.7, -0.1, -0.0},
    {11, 9, -1.0, -2.9, -0.1, 0.0},
    {11, 10, -0.2, -1.8, -0.1, 0.0},
    {11, 11, 2.6, -2.3, -0.1, 0.0},
    {12, 0, -2.0, 0.0, 0.0, 0.0},
    {12, 1, -0.2, -1.3, 0.0, -0.0},
    {12, 2, 0.3, 0.7, -0.0, 0.0},
    {12, 3, 1.2, 1.0, -0.0, -0.1},
    {12, 4, -1.3, -1.4, -0.0, 0.1},
    {12, 5, 0.6, -0.0, -0.0, -0.0},
    {12, 6, 0.6, 0.6, 0.1, -0.0},
    {12, 7, 0.5, -0.1, -0.0, -0.0},
    {12, 8, -0.1, 0.8, 0.0, 0.0},
    {12, 9, -0.4, 0.1, 0.0, -0.0},
    {12, 10, -0.2, -1.0, -0.1, -0.0},
    {12, 11, -1.3, 0.1, -0.0, 0.0},
    {12, 12, -0.7, 0.2, -0.1, -0.1},
};

double nas_magvar_km(double glat, double glon, double alt, double year)
{
    double c[MAXORD + 1][MAXORD + 1], cd[MAXORD + 1][MAXORD + 1], tc[MAXORD + 1][MAXORD + 1];
    double snorm[MAXORD + 1][MAXORD + 1], k[MAXORD + 1][MAXORD + 1];
    double p[MAXORD + 1][MAXORD + 1], dp[MAXORD + 1][MAXORD + 1];
    double sp[MAXORD + 1], cp[MAXORD + 1], fn[MAXORD + 1], fm[MAXORD + 1], pp[MAXORD + 1];
    const double a = 6378.137, b = 6356.7523142, re = 6371.2;
    const double a2 = a * a, b2 = b * b, c2 = a2 - b2, a4 = a2 * a2, b4 = b2 * b2, c4 = a4 - b4;
    const double dtr = PI / 180.0;
    double dt, rlon, rlat, srlon, srlat, crlon, crlat, srlat2, crlat2, q, q1, q2, ct, st, r2, r, d, ca, sa;
    double aor, ar, br = 0.0, bt = 0.0, bp = 0.0, bpp = 0.0, bx, by;
    int n, m, i;

    for (n = 0; n <= MAXORD; n++)
        for (m = 0; m <= MAXORD; m++)
            c[n][m] = cd[n][m] = tc[n][m] = snorm[n][m] = k[n][m] = p[n][m] = dp[n][m] = 0.0;
    for (i = 0; i < 90; i++) {
        n = (int)COEF[i][0];
        m = (int)COEF[i][1];
        c[m][n] = COEF[i][2];
        cd[m][n] = COEF[i][4];
        if (m != 0) {
            c[n][m - 1] = COEF[i][3];
            cd[n][m - 1] = COEF[i][5];
        }
    }
    /* Schmidt semi-normalised to unnormalised */
    snorm[0][0] = 1.0;
    fn[0] = 1.0;
    fm[0] = 0.0;
    for (n = 1; n <= MAXORD; n++) {
        double j = 2.0;
        snorm[0][n] = snorm[0][n - 1] * (double)(2 * n - 1) / (double)n;
        for (m = 0; m <= n; m++) {
            k[m][n] = (double)((n - 1) * (n - 1) - m * m) / (double)((2 * n - 1) * (2 * n - 3));
            if (m > 0) {
                double flnmj = (double)(n - m + 1) * j / (double)(n + m);
                snorm[m][n] = snorm[m - 1][n] * sqrt(flnmj);
                j = 1.0;
                c[n][m - 1] *= snorm[m][n];
                cd[n][m - 1] *= snorm[m][n];
            }
            c[m][n] *= snorm[m][n];
            cd[m][n] *= snorm[m][n];
        }
        fn[n] = (double)(n + 1);
        fm[n] = (double)n;
    }
    k[1][1] = 0.0;

    if (!(year >= EPOCH))
        year = EPOCH;
    if (year > LAST)
        year = LAST;
    dt = year - EPOCH;
    rlon = glon * dtr;
    rlat = glat * dtr;
    srlon = sin(rlon);
    srlat = sin(rlat);
    crlon = cos(rlon);
    crlat = cos(rlat);
    srlat2 = srlat * srlat;
    crlat2 = crlat * crlat;
    sp[0] = 0.0;
    cp[0] = 1.0;
    pp[0] = 1.0;
    p[0][0] = 1.0;
    dp[0][0] = 0.0;
    sp[1] = srlon;
    cp[1] = crlon;
    /* geodetic to spherical */
    q = sqrt(a2 - c2 * srlat2);
    q1 = alt * q;
    q2 = ((q1 + a2) / (q1 + b2)) * ((q1 + a2) / (q1 + b2));
    ct = srlat / sqrt(q2 * crlat2 + srlat2);
    st = sqrt(1.0 - ct * ct);
    r2 = alt * alt + 2.0 * q1 + (a4 - c4 * srlat2) / (q * q);
    r = sqrt(r2);
    d = sqrt(a2 * crlat2 + b2 * srlat2);
    ca = (alt + d) / r;
    sa = c2 * crlat * srlat / (r * d);
    for (m = 2; m <= MAXORD; m++) {
        sp[m] = sp[1] * cp[m - 1] + cp[1] * sp[m - 1];
        cp[m] = cp[1] * cp[m - 1] - sp[1] * sp[m - 1];
    }
    aor = re / r;
    ar = aor * aor;
    for (n = 1; n <= MAXORD; n++) {
        ar *= aor;
        for (m = 0; m <= n; m++) {
            double par, temp1, temp2;
            if (n == m) {
                p[m][n] = st * p[m - 1][n - 1];
                dp[m][n] = st * dp[m - 1][n - 1] + ct * p[m - 1][n - 1];
            } else if (n == 1 && m == 0) {
                p[m][n] = ct * p[m][n - 1];
                dp[m][n] = ct * dp[m][n - 1] - st * p[m][n - 1];
            } else {
                double p2 = m > n - 2 ? 0.0 : p[m][n - 2], dp2 = m > n - 2 ? 0.0 : dp[m][n - 2];
                p[m][n] = ct * p[m][n - 1] - k[m][n] * p2;
                dp[m][n] = ct * dp[m][n - 1] - st * p[m][n - 1] - k[m][n] * dp2;
            }
            tc[m][n] = c[m][n] + dt * cd[m][n];
            if (m != 0)
                tc[n][m - 1] = c[n][m - 1] + dt * cd[n][m - 1];
            par = ar * p[m][n];
            if (m == 0) {
                temp1 = tc[m][n] * cp[m];
                temp2 = tc[m][n] * sp[m];
            } else {
                temp1 = tc[m][n] * cp[m] + tc[n][m - 1] * sp[m];
                temp2 = tc[m][n] * sp[m] - tc[n][m - 1] * cp[m];
            }
            bt -= ar * temp1 * dp[m][n];
            bp += fm[m] * temp2 * par;
            br += fn[n] * temp1 * par;
            if (st == 0.0 && m == 1) {
                pp[n] = n == 1 ? pp[n - 1] : ct * pp[n - 1] - k[m][n] * pp[n - 2];
                bpp += fm[m] * temp2 * ar * pp[n];
            }
        }
    }
    bp = st == 0.0 ? bpp : bp / st;
    bx = -bt * ca - br * sa;
    by = bp;
    return atan2(by, bx) / dtr;
}

double nas_magvar(double lat, double lon, double year) { return nas_magvar_km(lat, lon, 0.0, year); }

double nas_decimal_year(int64_t unix_s)
{
    /* days from 1970-01-01 to the start of each year, by the Gregorian rules */
    if (unix_s < 0)
        return 1970.0;
    int64_t days = unix_s / 86400;
    int y = 1970;
    for (;;) {
        int len = (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)) ? 366 : 365;
        if (days < len || y > 9999)
            return (double)y + ((double)days + (double)(unix_s - (unix_s / 86400) * 86400) / 86400.0) / (double)len;
        days -= len;
        y++;
    }
}

double nas_true_to_mag(double true_deg, double lat, double lon, double year)
{
    double m = fmod(true_deg - nas_magvar(lat, lon, year), 360.0);
    return m < 0.0 ? m + 360.0 : m;
}

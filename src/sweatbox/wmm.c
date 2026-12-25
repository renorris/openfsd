/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Magnetic variation from the World Magnetic Model WMM2025 (degree and order
 * 12, valid 2025.0 to 2030.0). The coefficients are the file WMM.COF of NOAA's
 * National Centers for Environmental Information and the British Geological
 * Survey, a work of the U.S. government in the public domain
 * (https://www.ncei.noaa.gov/products/world-magnetic-model); the method is the
 * one of the model's technical report. tests/unit/test_sbx_files.c compares the
 * result with NOAA's published test values. */
#include "sweatbox/aptdat.h"

#include <math.h>

#define DEG 12
#define EPOCH 2025.0
#define RAD (3.14159265358979323846 / 180.0)

/* g, h in nT and their change a year, for n = 1..12, m = 0..n */
static const double coef[DEG * (DEG + 3) / 2][4] = {
    {-29351.8, 0.0, 12.0, 0.0}, {-1410.8, 4545.4, 9.7, -21.5}, {-2556.6, 0.0, -11.6, 0.0},
    {2951.1, -3133.6, -5.2, -27.7}, {1649.3, -815.1, -8.0, -12.1}, {1361.0, 0.0, -1.3, 0.0},
    {-2404.1, -56.6, -4.2, 4.0}, {1243.8, 237.5, 0.4, -0.3}, {453.6, -549.5, -15.6, -4.1},
    {895.0, 0.0, -1.6, 0.0}, {799.5, 278.6, -2.4, -1.1}, {55.7, -133.9, -6.0, 4.1}, {-281.1, 212.0, 5.6, 1.6},
    {12.1, -375.6, -7.0, -4.4}, {-233.2, 0.0, 0.6, 0.0}, {368.9, 45.4, 1.4, -0.5}, {187.2, 220.2, 0.0, 2.2},
    {-138.7, -122.9, 0.6, 0.4}, {-142.0, 43.0, 2.2, 1.7}, {20.9, 106.1, 0.9, 1.9}, {64.4, 0.0, -0.2, 0.0},
    {63.8, -18.4, -0.4, 0.3}, {76.9, 16.8, 0.9, -1.6}, {-115.7, 48.8, 1.2, -0.4}, {-40.9, -59.8, -0.9, 0.9},
    {14.9, 10.9, 0.3, 0.7}, {-60.7, 72.7, 0.9, 0.9}, {79.5, 0.0, 0.0, 0.0}, {-77.0, -48.9, -0.1, 0.6},
    {-8.8, -14.4, -0.1, 0.5}, {59.3, -1.0, 0.5, -0.8}, {15.8, 23.4, -0.1, 0.0}, {2.5, -7.4, -0.8, -1.0},
    {-11.1, -25.1, -0.8, 0.6}, {14.2, -2.3, 0.8, -0.2}, {23.2, 0.0, -0.1, 0.0}, {10.8, 7.1, 0.2, -0.2},
    {-17.5, -12.6, 0.0, 0.5}, {2.0, 11.4, 0.5, -0.4}, {-21.7, -9.7, -0.1, 0.4}, {16.9, 12.7, 0.3, -0.5},
    {15.0, 0.7, 0.2, -0.6}, {-16.8, -5.2, 0.0, 0.3}, {0.9, 3.9, 0.2, 0.2}, {4.6, 0.0, 0.0, 0.0},
    {7.8, -24.8, -0.1, -0.3}, {3.0, 12.2, 0.1, 0.3}, {-0.2, 8.3, 0.3, -0.3}, {-2.5, -3.3, -0.3, 0.3},
    {-13.1, -5.2, 0.0, 0.2}, {2.4, 7.2, 0.3, -0.1}, {8.6, -0.6, -0.1, -0.2}, {-8.7, 0.8, 0.1, 0.4},
    {-12.9, 10.0, -0.1, 0.1}, {-1.3, 0.0, 0.1, 0.0}, {-6.4, 3.3, 0.0, 0.0}, {0.2, 0.0, 0.1, 0.0},
    {2.0, 2.4, 0.1, -0.2}, {-1.0, 5.3, 0.0, 0.1}, {-0.6, -9.1, -0.3, -0.1}, {-0.9, 0.4, 0.0, 0.1},
    {1.5, -4.2, -0.1, 0.0}, {0.9, -3.8, -0.1, -0.1}, {-2.7, 0.9, 0.0, 0.2}, {-3.9, -9.1, 0.0, 0.0},
    {2.9, 0.0, 0.0, 0.0}, {-1.5, 0.0, 0.0, 0.0}, {-2.5, 2.9, 0.0, 0.1}, {2.4, -0.6, 0.0, 0.0},
    {-0.6, 0.2, 0.0, 0.1}, {-0.1, 0.5, -0.1, 0.0}, {-0.6, -0.3, 0.0, 0.0}, {-0.1, -1.2, 0.0, 0.1},
    {1.1, -1.7, -0.1, 0.0}, {-1.0, -2.9, -0.1, 0.0}, {-0.2, -1.8, -0.1, 0.0}, {2.6, -2.3, -0.1, 0.0},
    {-2.0, 0.0, 0.0, 0.0}, {-0.2, -1.3, 0.0, 0.0}, {0.3, 0.7, 0.0, 0.0}, {1.2, 1.0, 0.0, -0.1},
    {-1.3, -1.4, 0.0, 0.1}, {0.6, 0.0, 0.0, 0.0}, {0.6, 0.6, 0.1, 0.0}, {0.5, -0.1, 0.0, 0.0},
    {-0.1, 0.8, 0.0, 0.0}, {-0.4, 0.1, 0.0, 0.0}, {-0.2, -1.0, -0.1, 0.0}, {-1.3, 0.1, 0.0, 0.0},
    {-0.7, 0.2, -0.1, -0.1},
};

double sbx_magvar_west(double lat, double lon, double alt_ft, double year)
{
    const double a = 6378.137, e2 = 0.0066943799901413165, re = 6371.2; /* WGS84, km; the model's radius */
    double p[DEG + 1][DEG + 1], d[DEG + 1][DEG + 1], cm[DEG + 1], sm[DEG + 1];
    double h = alt_ft * 0.0003048, dt, la, rc, px, pz, r, sp, cp, k, x = 0, y = 0, z = 0, psi, north;
    int n, m, i = 0;
    if (!(lat >= -90 && lat <= 90 && lon >= -360 && lon <= 360))
        return 0.0;
    if (!(h > -10 && h < 600))
        h = 0;
    dt = (year > 2015 ? year < 2040 ? year : 2040 : 2015) - EPOCH;
    lat = lat > 89.99 ? 89.99 : lat < -89.99 ? -89.99 : lat; /* no direction is north at a pole */
    /* from the ellipsoid to the ball */
    la = lat * RAD;
    rc = a / sqrt(1 - e2 * sin(la) * sin(la));
    px = (rc + h) * cos(la);
    pz = (rc * (1 - e2) + h) * sin(la);
    r = sqrt(px * px + pz * pz);
    sp = pz / r;
    cp = px / r;
    /* Legendre functions with Schmidt's normalization, and their slopes */
    p[0][0] = 1;
    d[0][0] = 0;
    for (n = 1; n <= DEG; n++) {
        for (m = 0; m <= n; m++) {
            if (m == n) {
                k = n == 1 ? 1 : sqrt(1 - 1 / (2.0 * n));
                p[n][n] = k * cp * p[n - 1][n - 1];
                d[n][n] = k * (cp * d[n - 1][n - 1] - sp * p[n - 1][n - 1]);
            } else {
                double q = sqrt((double)(n * n - m * m)), s = n - 2 >= m ? sqrt((double)((n - 1) * (n - 1) - m * m)) : 0;
                p[n][m] = ((2 * n - 1) * sp * p[n - 1][m] - (s > 0 ? s * p[n - 2][m] : 0)) / q;
                d[n][m] = ((2 * n - 1) * (sp * d[n - 1][m] + cp * p[n - 1][m]) - (s > 0 ? s * d[n - 2][m] : 0)) / q;
            }
        }
    }
    for (m = 0; m <= DEG; m++) {
        cm[m] = cos(m * lon * RAD);
        sm[m] = sin(m * lon * RAD);
    }
    k = re / r * (re / r);
    for (n = 1; n <= DEG; n++) {
        k *= re / r;
        for (m = 0; m <= n; m++, i++) {
            double g = coef[i][0] + dt * coef[i][2], c = coef[i][1] + dt * coef[i][3];
            double v = g * cm[m] + c * sm[m];
            x -= k * v * d[n][m];
            y += k * m * (g * sm[m] - c * cm[m]) * p[n][m];
            z -= k * (n + 1) * v * p[n][m];
        }
    }
    y /= cp;
    psi = asin(sp > 1 ? 1 : sp < -1 ? -1 : sp) - la;
    north = x * cos(psi) - z * sin(psi);
    return -atan2(y, north) / RAD;
}

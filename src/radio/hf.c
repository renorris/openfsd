/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* HF propagation after ITU-R P.533, small and quick: the same physics (control
 * points, hops between a spherical earth and the layers, absorption, noise),
 * with the ionosphere from under 4 KB of coefficients in place of 130 MB of
 * maps. Where the numbers come from:
 *   - sun: The Astronomical Almanac, low precision formulas (0.01 degrees);
 *   - foE: ITU-R P.1239 section 4;
 *   - foF2 and M(3000)F2: a least-squares fit of ours to the CCIR monthly
 *     medians (ITU-R P.1239), in the CCIR's own form: modified dip latitude,
 *     longitude, local time, season, sunspot number. In place of the maps'
 *     34,000 coefficients the 600 and 220 that matter most. Weighted over the
 *     earth, all hours, months and R12 of 10 to 150: 7 % rms from the maps in
 *     foF2, 2 % in M(3000)F2. These are medians of a month: no storms, no
 *     sporadic E, no day unlike the others;
 *   - geomagnetic field: a fit to the one of P.1239 section 2;
 *   - F2 mirror height, maximum usable frequencies, loss above them, loss
 *     terms: P.533 sections 3 and 5.2. Over 9,000 km its section 5.3
 *     (Dambolt and Suessmann), mixed with the other from 7,000 km on;
 *   - absorption: P.533 section 5.2.2; its tables of the noon value and of the
 *     exponent over the day are one smooth function here (rms 9 %): about
 *     cos(0.881 chi)^1.5, more in winter than the sun alone would give;
 *   - auroral loss: P.533 table 2 as a product of latitude and time;
 *   - ground wave: a fit to the residue series over a smooth earth (ITU-R
 *     P.368 and its handbook; checked against NTIA's LFMF), 3 dB rms, with the
 *     height gain of an aircraft;
 *   - noise: ITU-R P.372, its atmospheric noise maps (CCIR 322) again as a fit.
 * What P.533 switches at a limit (MUF, screening by the E layer, the lowest
 * elevation) is a slope of a few dB here: an aircraft that flies on hears a
 * signal fade, not stop.
 *
 * Against the ITU's own software, 162,000 predictions on 322 circuits: the
 * MUF 8 % rms, the signal-to-noise ratio 5 dB rms, and 94 in 100 agree on who
 * is heard. tests/unit/test_hf.c keeps a sample of them. */
#include "radio/hf.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#define PI_F 3.14159265f
#define TURN_D 6.28318530717958647692
#define RAD_D 0.01745329251994329577
#define EARTH_KM 6371.0f
#define E_KM 110.0f          /* mirror height of the E layer */
#define LZ_DB 9.14f          /* P.533: "not otherwise included", fading and polarisation among it */
#define NO_PATH_DB 999.0f
#define MODES_F2 3           /* the lowest F2 mode and the next two */
#define MODES_E 2
#define SAMPLES 9            /* of the D and E layers along the path */
#define CROSSINGS 16         /* of the D layer on a long path */

/* ---- tables --------------------------------------------------------------- */

/* Sparse coefficients: for each group (season x sunspots) how many, the steps
 * from one index to the next, the values. */
static const uint8_t fof2_n[14] = {
    162, 66, 111, 42, 38, 11, 72, 25, 20, 8, 23, 9, 11, 3,
};
static const uint8_t fof2_step[601] = {
    0, 1, 1, 1, 1, 1, 1, 1, 1, 9, 2, 2, 11, 1, 1, 1, 1, 1, 1, 1, 1, 9, 1, 1, 1, 2, 10, 1, 1, 2, 12, 1, 4,
    11, 1, 1, 1, 1, 2, 2, 9, 1, 14, 1, 1, 2, 2, 10, 1, 1, 2, 12, 1, 1, 1, 1, 12, 1, 1, 1, 1, 14, 2, 12, 1,
    15, 1, 1, 1, 1, 12, 1, 1, 3, 2, 1, 10, 15, 1, 1, 13, 1, 1, 2, 3, 9, 1, 1, 2, 12, 2, 1, 13, 1, 1, 2, 12,
    1, 1, 2, 12, 1, 1, 1, 1, 2, 10, 1, 1, 2, 13, 16, 15, 1, 1, 14, 1, 1, 14, 1, 1, 2, 12, 1, 15, 1, 1, 2,
    12, 1, 1, 1, 1, 12, 1, 1, 2, 12, 1, 15, 1, 1, 1, 1, 12, 2, 14, 1, 1, 2, 12, 1, 1, 2, 12, 2, 2, 12, 2, 2,
    13, 1, 0, 1, 1, 1, 1, 1, 1, 1, 9, 3, 13, 1, 1, 1, 1, 1, 2, 10, 1, 2, 12, 1, 1, 18, 12, 1, 2, 1, 12, 16,
    1, 1, 1, 1, 2, 12, 14, 2, 4, 42, 16, 1, 15, 1, 3, 12, 17, 16, 1, 14, 34, 14, 1, 2, 13, 2, 15, 63, 2, 14,
    48, 17, 33, 30, 48, 1, 0, 1, 1, 1, 1, 3, 9, 1, 1, 1, 3, 1, 9, 1, 1, 4, 1, 9, 1, 3, 1, 1, 1, 9, 1, 1, 14,
    1, 3, 12, 1, 1, 1, 1, 2, 10, 1, 1, 1, 1, 12, 1, 15, 2, 1, 1, 13, 1, 2, 12, 2, 1, 1, 12, 1, 3, 2, 10, 2,
    1, 2, 11, 1, 15, 20, 12, 2, 2, 3, 1, 8, 4, 31, 13, 1, 1, 2, 12, 2, 1, 29, 2, 2, 12, 1, 18, 13, 1, 1, 2,
    12, 1, 15, 1, 2, 20, 11, 1, 1, 12, 16, 17, 31, 1, 2, 29, 16, 2, 14, 7, 10, 0, 3, 13, 1, 1, 4, 26, 1, 1,
    1, 1, 1, 2, 1, 8, 2, 2, 12, 1, 1, 1, 1, 13, 2, 14, 2, 3, 26, 2, 14, 1, 15, 32, 16, 16, 32, 52, 76, 128,
    48, 32, 32, 0, 1, 1, 1, 1, 1, 1, 10, 1, 2, 13, 3, 3, 11, 1, 1, 1, 1, 2, 9, 1, 1, 2, 13, 18, 13, 2, 78,
    16, 16, 17, 15, 16, 64, 64, 48, 80, 16, 0, 2, 15, 15, 18, 14, 1, 2, 15, 78, 16, 0, 1, 1, 1, 1, 1, 3, 8,
    4, 12, 1, 1, 1, 14, 3, 1, 11, 1, 1, 1, 2, 1, 11, 2, 13, 1, 1, 1, 3, 10, 1, 2, 1, 12, 1, 1, 2, 1, 11, 16,
    1, 1, 3, 11, 2, 15, 18, 13, 2, 14, 1, 1, 62, 1, 1, 14, 2, 14, 16, 1, 15, 1, 1, 2, 12, 1, 47, 97, 3, 13,
    16, 47, 0, 1, 3, 12, 18, 1, 13, 1, 1, 2, 12, 2, 1, 1, 14, 2, 13, 3, 29, 2, 31, 64, 14, 129, 239, 0, 1,
    1, 3, 1, 26, 5, 11, 2, 2, 12, 3, 13, 1, 19, 14, 15, 31, 1, 79, 0, 16, 34, 15, 31, 1, 63, 2, 0, 2, 15, 2,
    2, 1, 11, 19, 3, 25, 4, 12, 2, 3, 11, 2, 15, 48, 16, 15, 144, 255, 33, 0, 17, 15, 1, 15, 2, 1, 13, 144,
    0, 1, 17, 2, 12, 2, 30, 33, 49, 46, 241, 16, 66, 30,
};
static const int16_t fof2_v[601] = {
    14388, -2917, -2482, 979, -616, 620, 400, -191, 260, -237, 90, 73, -5228, 1979, 2752, -298, 788, -844,
    -474, 259, -300, 143, 382, 153, -203, -54, -497, 2182, 693, -333, -33, -146, 114, 1457, 526, -395, 354,
    -64, -137, 43, -8, 129, -360, 244, 959, -116, 46, 131, 92, 107, -116, 156, 333, 70, 111, -153, 49, -81,
    39, 51, -49, 592, 61, 164, -1043, -90, -233, -1383, 145, -859, 1250, 742, -93, -96, 73, -92, 1127,
    -1660, 268, 119, -382, -323, -1086, -543, -60, 870, 446, -332, -168, -49, 761, 73, -240, -869, 340, 84,
    -309, -438, -300, -268, 348, -66, -389, -78, 147, 111, -65, 357, 158, -65, -387, -97, -222, -862, -367,
    -1338, 1096, 517, -371, 617, 892, 306, -149, -448, -581, -1228, -375, 103, -648, 539, 227, -112, -140,
    -87, 546, 469, -91, 65, -394, -278, -346, -13, -64, 147, 382, -460, -73, 337, -190, -58, -324, 539, 367,
    151, -174, 188, 110, 460, -527, 107, 353, -243, 3991, -137, -347, 418, -379, 139, 153, -80, 149, 67,
    -1683, -670, 377, -576, 199, -110, 102, -67, 164, 78, -480, 657, 802, -102, 482, 657, -94, -457, -35,
    -263, -503, 466, -155, 75, 73, 66, 16, 119, 51, 123, 182, 708, 373, -168, 158, 82, -245, 422, -84, 151,
    124, -110, 42, -92, 233, -177, 214, -434, 179, -161, -197, 105, 149, -49, -101, -118, 800, -251, -169,
    370, -89, -83, -1442, -960, -75, 808, 263, -144, -254, -305, 116, 94, 104, 246, 1571, 470, -353, -382,
    372, -286, 193, -85, 628, 1072, -772, 119, 60, -152, 192, -207, -121, -420, 500, 363, -248, -230, -70,
    -110, 292, 65, 116, 75, 128, -84, -89, 308, -87, 163, 85, 198, 278, -172, 68, -904, 211, 146, -106,
    -851, 284, 244, -155, -796, 588, -223, 220, 100, -536, -117, 197, -291, 194, 529, -85, -45, 86, 92,
    -182, -126, -206, 289, 211, 145, -209, -90, -168, 200, -281, 165, 327, 367, -185, 119, -179, -176, 155,
    -292, -5, 335, -394, -84, 183, 642, 363, 319, -275, 136, 130, 56, -86, 622, -507, -474, 265, 161, 769,
    591, 121, 555, -180, 124, -78, -150, 130, 105, 457, 802, 140, -80, -220, 170, -130, 168, -194, 89, -65,
    188, 52, 72, 215, -225, -136, 108, -200, 128, 176, -164, -238, 162, -204, 91, 82, -213, 115, 62, -34,
    87, 233, 258, -188, -268, -71, -89, -252, -82, -95, 54, 128, -93, -159, 223, 70, -73, -127, 93, 143,
    -121, -172, 215, 75, -144, -174, 311, 119, -42, -125, 94, -71, 59, -73, 254, -170, -219, -103, 98, -66,
    -75, 63, -55, -1233, 317, 296, -67, 152, -211, -62, 89, -92, 679, 509, -433, 252, -89, 60, 54, 127,
    -366, -505, -140, -140, 77, 152, -108, -216, -85, -213, -163, 97, -69, 124, -69, -97, 121, 101, -372,
    -59, -93, -81, -33, -140, -141, -56, 58, -50, 68, 58, 204, -234, -960, 1006, 993, -533, 650, 656, 86,
    -115, 77, -66, 115, -275, 177, 245, -101, 74, -92, 81, -103, 88, 106, 93, -162, -445, -150, 104, 81,
    172, 238, -65, 138, 115, -98, 424, -234, 84, -141, 70, 87, -408, 70, 135, 106, -92, -163, -179, -123,
    -237, -499, 160, -94, -51, 59, 353, 84, -56, 124, -60, 141, 60, -80, 50, 60, 56, 126, -36, 55, -101,
    -147, -67, 96, -104, -79, -108, -82, 86, -174, 36, 351, -96, -80, -56, 102, -142, -74, 146, 67, -84, 80,
    49, 124, -54, 82, 68, -57, 49, -66, 0, -77, 74, 166, -80, -85, -86, -151, -105, 63, 60, -62, -47, -60,
    76, 126, 95, 45, -81, 56, 58, -70, -346, -64, -51,
};
static const uint8_t m3k_n[10] = {
    101, 20, 45, 11, 13, 2, 20, 4, 5, 0,
};
static const uint8_t m3k_step[221] = {
    9, 1, 1, 1, 2, 13, 14, 1, 1, 1, 1, 2, 10, 1, 2, 1, 2, 10, 1, 1, 1, 1, 2, 12, 2, 12, 1, 1, 3, 13, 16, 1,
    2, 12, 20, 27, 1, 1, 1, 14, 5, 11, 1, 14, 1, 1, 16, 14, 1, 1, 1, 13, 2, 14, 1, 5, 28, 2, 28, 1, 15, 16,
    16, 1, 15, 1, 15, 1, 15, 1, 1, 2, 12, 1, 1, 14, 1, 1, 14, 1, 1, 14, 1, 2, 14, 15, 1, 15, 1, 1, 16, 14,
    1, 1, 14, 2, 15, 1, 14, 1, 1, 9, 2, 1, 13, 16, 2, 1, 2, 14, 13, 1, 1, 2, 15, 14, 2, 189, 16, 255, 49, 9,
    3, 1, 1, 11, 1, 2, 2, 1, 11, 1, 1, 1, 1, 1, 10, 2, 1, 1, 2, 26, 1, 15, 1, 16, 1, 1, 1, 12, 64, 4, 60,
    48, 16, 6, 10, 1, 2, 61, 16, 48, 32, 32, 17, 31, 9, 1, 3, 45, 1, 1, 1, 28, 4, 28, 32, 9, 1, 5, 10, 1, 3,
    12, 16, 3, 3, 12, 14, 3, 9, 32, 10, 1, 3, 28, 1, 2, 13, 1, 2, 15, 1, 12, 3, 13, 3, 29, 32, 64, 16, 64,
    9, 1, 2, 1, 9, 4, 1, 46, 2,
};
static const int16_t m3k_v[221] = {
    23784, 367, 498, -508, 286, -78, 76, -1048, -1033, 418, -172, 92, -76, -68, 171, -71, -81, -784, 1085,
    590, 97, 352, -163, -56, 79, 130, 72, 26, 149, 118, 68, -44, 99, -50, 41, 50, -113, -59, -64, 276, -48,
    -194, 657, 186, -1467, -222, -154, 138, 314, -111, 97, -105, 263, -40, -554, -62, -124, 70, 129, -158,
    -120, -143, -173, -390, 146, 504, -162, -228, -241, -195, -382, 122, -125, -485, -126, 508, 633, -114,
    -172, 91, 79, -294, 49, 80, -336, 363, 103, -140, 226, 204, 273, 388, -544, -191, 137, -241, 222, 132,
    79, -122, 245, -1856, 267, 155, 75, 55, -440, -161, -82, -96, -101, -227, 146, 230, 67, 130, 126, 69,
    70, 0, -184, -211, 69, 90, 68, 1314, -1051, 185, 79, 173, -140, -84, -110, -124, -90, 71, -623, 192,
    -252, 368, -310, 120, 208, -93, 148, 133, 126, -129, 79, -38, -211, 65, -299, 112, -128, -81, 149, 116,
    99, 111, 89, 250, -108, 222, 146, 77, -118, 99, -74, -253, -115, 81, 177, -223, 88, -79, -57, -75, -55,
    42, -157, 170, 65, -62, 101, -59, 55, 100, 49, 48, -59, -79, 113, -105, -113, 178, 142, 80, -64, -56,
    89, -181, -73, -50, -76, -47, -139, 62, 44, 98, -234, -116, -57, -58, -66, 54, 51, -63, 38, 69, 55,
};
static const uint8_t storm_n[3] = {
    60, 36, 14,
};
static const uint8_t storm_step[110] = {
    0, 1, 1, 1, 1, 1, 1, 2, 1, 2, 5, 1, 1, 2, 4, 3, 5, 8, 2, 1, 1, 1, 4, 2, 2, 3, 1, 2, 21, 1, 5, 2, 1, 1,
    6, 3, 1, 1, 15, 4, 2, 2, 2, 4, 6, 5, 20, 1, 2, 2, 18, 16, 1, 1, 2, 4, 12, 21, 1, 6, 0, 1, 2, 8, 5, 2, 1,
    21, 2, 1, 1, 1, 1, 5, 5, 8, 16, 2, 2, 1, 11, 4, 13, 7, 1, 1, 14, 24, 6, 34, 2, 6, 1, 31, 9, 31, 1, 3, 2,
    5, 29, 4, 2, 10, 24, 2, 24, 14, 1, 23,
};
static const int16_t storm_v[110] = {
    2147, 184, 137, -120, -112, -25, 138, 560, -96, 90, -63, -129, -44, 53, -132, -30, 88, 203, 484, -268,
    -465, 286, 50, 117, -124, 84, 85, 121, -1156, -1705, -473, 174, 165, 89, -44, 161, -177, -197, 145,
    -571, -1851, 1364, 425, -156, -101, -267, 4031, -2018, 703, 1196, 162, 439, 537, 1610, -73, 57, -328,
    -1928, 1785, -491, 92, -78, 127, -72, -65, 43, -52, -529, -375, 149, -103, 104, -304, -91, 330, -138,
    -178, -140, -222, -178, 86, 205, 105, 2611, 370, 1340, -297, -980, -509, -3469, -1093, -96, 269, 992,
    441, 1654, -74, 37, -51, -45, -143, -85, -91, 41, -29, 90, -112, 163, 166, 95,
};
static const int16_t curve[80] = {
    2266, -458, -131, -47, -66, 947, -7055, -1065, 287, 98, -17987, -4357, -754, -157, -101, -25379, 15148,
    1677, -3415, -1236, -332, -331, -289, 542, 45, -2888, -2545, 341, 2133, 760, 510, -2623, 42, -2490,
    -237, 5680, 5332, -2208, -10850, -3081, 2354, 663, 49, -263, -19, -2927, 2031, -347, 424, -170, 9053,
    190, -383, 798, -13, 10748, -6603, 244, 894, 815, 198, 99, 191, -384, -106, 2340, 869, -394, -1025,
    -638, -207, 1628, -586, 1631, 361, -5027, -1917, 826, 6167, 2673,
};
static const float field[8][24] = {
    {-0.6395f, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0.3473f, 0.2687f, 1.6407f, 0, 0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {1.9821f, -0.1096f, 0.0509f, 0.2133f, 0.1156f, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {-0.6936f, -0.5042f, -2.7240f, -0.1906f, -0.0808f, -0.1873f, -0.0656f, 0, -0.5324f, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {-2.1528f, 0.0881f, -0.1435f, -0.2638f, -0.1827f, -0.0041f, 0.0866f, 0, -0.3268f, -0.5776f, -0.1508f, 0,
     0, 0, 0, 0, -0.1021f, 0, 0, 0, 0, 0, 0, 0},
    {0.4389f, 0.3200f, 1.4958f, 0.2163f, 0.1045f, 0.1834f, 0.0582f, 0, 0.6462f, 0.6437f, 0.1541f, -0.2779f,
     0.1276f, 0, 0, 0, 0.5993f, -0.4465f, 0.0446f, 0, 0, 0, 0, 0},
    {1.7751f, -0.0383f, 0.1034f, 0.0621f, 0.0811f, 0.0360f, -0.0377f, 0, 1.8213f, -0.1570f, 0.3261f, -0.2580f,
     -0.0422f, 0.0894f, 0.0055f, 0, 0.1265f, 0.3526f, -0.2542f, -0.1693f, 0.0316f, 0, 0, 0},
    {-0.0787f, -0.0374f, -0.3293f, -0.0919f, -0.0444f, -0.0662f, -0.0143f, 0, -0.1089f, -0.0140f, -0.3407f, -0.0659f,
     -0.0307f, -0.0673f, 0.0022f, 0, 0.8638f, -0.0564f, 0.1029f, -0.0856f, -0.0176f, 0, 0, 0},
};

/* The absorption layer penetration factor of P.533 figure 2, times 100, at
 * vertical frequencies of 0, 0.1 .. 2.3 foE. */
static const uint8_t penetration[24] = {
    39, 46, 47, 52, 59, 69, 79, 92, 109, 129, 148, 156, 135, 125, 119, 115, 112, 109, 108, 107, 107, 107, 106, 106,
};

/* P.533 table 2 as latitude times time. Geomagnetic latitude 40, 45 .. 80, in
 * per cent; tenths of a dB for hops up to 2,500 km and longer ones, in winter,
 * equinox and summer, at local times 2:30, 5:30 .. 23:30. */
static const uint8_t aurora_lat[10] = {0, 9, 18, 28, 45, 100, 91, 54, 33, 33};
static const uint8_t aurora_time[2][3][8] = {
    {{65, 154, 144, 29, 17, 58, 81, 56}, {65, 124, 199, 95, 60, 84, 109, 144}, {61, 51, 76, 58, 51, 89, 100, 91}},
    {{52, 64, 67, 19, 6, 36, 45, 94}, {38, 53, 78, 90, 41, 69, 102, 76}, {52, 81, 70, 25, 44, 28, 62, 57}},
};

/* ---- arithmetic ------------------------------------------------------------ */

/* Not a number: lo. */
static inline float clampf(float x, float lo, float hi)
{
    return x > lo ? (x < hi ? x : hi) : lo;
}

static inline float maxf(float a, float b)
{
    return a > b ? a : b;
}

static inline float minf(float a, float b)
{
    return a < b ? a : b;
}

/* log2 to 3e-5, for 1e-37 < x < 1e38. */
static inline float lg2(float x)
{
    uint32_t i;
    float m;
    memcpy(&i, &x, sizeof i);
    {
        float e = (float)((int32_t)(i >> 23) - 127);
        i = (i & 0x007fffffu) | 0x3f800000u;
        memcpy(&m, &i, sizeof m);
        m -= 1.0f;
        return e + m * (1.0f + (1.0f - m) * (0.442664f + m * (-0.2768765f + m * (0.1856049f + m * (-0.0995773f +
                                                                                               m * 0.0268684f)))));
    }
}

/* 2^x to 2e-6; x is held between -120 and 120. */
static inline float ex2(float x)
{
    float t = clampf(x, -120.0f, 120.0f) + 128.0f, f, m;
    int32_t n = (int32_t)t;
    uint32_t i = (uint32_t)(n - 1) << 23;
    f = t - (float)n;
    memcpy(&m, &i, sizeof m);
    f = f * (1.0f + (1.0f - f) * (-0.3068511f + f * (-0.0666798f + f * (-0.0108626f - f * 0.0018992f))));
    return m * (1.0f + f);
}

static inline float db10(float x)
{
    return 3.01029996f * lg2(x);
}

static inline float from_db10(float x)
{
    return ex2(x * 0.332192809f);
}

/* Sine and cosine of 0..pi, to 4e-6. */
static inline void sincos_pi(float a, float *s, float *c)
{
    float y = a - 0.5f * PI_F, q = y * y;
    *s = 1.0f + q * (-0.5f + q * (4.1666667e-2f + q * (-1.3888889e-3f + q * (2.4801587e-5f - q * 2.7557319e-7f))));
    *c = -y * (1.0f + q * (-0.16666667f + q * (8.3333333e-3f + q * (-1.9841270e-4f + q * 2.7557319e-6f))));
}

static inline float dot3(const float *a, const float *b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/* A smooth max(0, x): a corner of width w. */
static inline float ramp(float x, float w)
{
    float y = x / w;
    if (y > 20.0f)
        return x;
    return w * 0.693147181f * lg2(1.0f + ex2(1.44269504f * maxf(y, -40.0f)));
}

/* ---- the sky at a moment ----------------------------------------------------- */

static void unpack(const uint8_t *n, int groups, const uint8_t *step, const int16_t *v, const float *weight, float unit,
                   float *out)
{
    int g, i;
    for (g = 0; g < groups; g++) {
        float w = weight[g] * unit;
        unsigned at = 0;
        for (i = 0; i < n[g]; i++) {
            at += *step++;
            out[at] += w * (float)*v++;
        }
    }
}

void hf_sky_at(const radio_env *env, hf_sky *k)
{
    /* Without a moment: the evening of an equinox, a middling sun. */
    int64_t unix_s = env != NULL ? env->unix_s : (int64_t)953575200;
    float ssn = clampf(env != NULL ? env->ssn : 70.0f, 0.0f, 160.0f); /* P.533: no more above 160 */
    double day = (double)unix_s / 86400.0, n = day - 10957.5;       /* since 1970; since J2000.0 */
    double mean = RAD_D * fmod(280.460 + 0.9856474 * n, 360.0), anomaly = RAD_D * fmod(357.528 + 0.9856003 * n, 360.0);
    double lambda = mean + RAD_D * (1.915 * sin(anomaly) + 0.020 * sin(2.0 * anomaly));
    double turned = RAD_D * fmod(280.46062 + 360.98564737 * n, 360.0), ut = TURN_D * fmod(day, 1.0);
    double year = TURN_D * fmod(day / 365.2425, 1.0);
    double sx = cos(lambda), sy = 0.9174821 * sin(lambda), sz = 0.3977772 * sin(lambda);
    double ct = cos(turned), st = sin(turned);
    float a1 = (float)cos(year), b1 = (float)sin(year), a2 = a1 * a1 - b1 * b1, b2 = 2.0f * a1 * b1;
    float r = (ssn - 80.0f) / 70.0f, g[14], flux;
    int i;

    g[0] = 1.0f, g[2] = a1, g[4] = b1, g[6] = a2, g[8] = b2;
    g[10] = a2 * a1 - b2 * b1, g[12] = a2 * b1 + b2 * a1;
    for (i = 0; i < 14; i += 2)
        g[i + 1] = g[i] * r;
    memset(k, 0, sizeof *k);
    unpack(fof2_n, 14, fof2_step, fof2_v, g, 1.0f / 2048.0f, &k->layer[0][0]);
    unpack(m3k_n, 10, m3k_step, m3k_v, g, 1.0f / 8192.0f, &k->layer[0][0]);
    g[1] = a1, g[2] = b1;
    unpack(storm_n, 3, storm_step, storm_v, g, 1.0f / 32.0f, &k->storm[0][0]);

    /* The sun over the turning earth, now and one, two and three hours ago. */
    k->sun[0][0] = (float)(sx * ct + sy * st);
    k->sun[0][1] = (float)(sy * ct - sx * st);
    for (i = 0; i < 4; i++) {
        k->sun[i][2] = (float)sz;
        if (i > 0) {
            k->sun[i][0] = k->sun[i - 1][0] * 0.9659258f - k->sun[i - 1][1] * 0.2588190f;
            k->sun[i][1] = k->sun[i - 1][1] * 0.9659258f + k->sun[i - 1][0] * 0.2588190f;
        }
    }
    k->ut_c = (float)cos(ut), k->ut_s = (float)sin(ut);
    k->season = (float)(sz / 0.3977772);
    k->winter = a1;
    k->ssn = ssn;
    flux = 63.7f + ssn * (0.728f + 0.00089f * ssn);
    k->foe4 = 1.0f + 0.0094f * (flux - 66.0f);
    k->foe4_night = 0.004f * (1.0f + 0.021f * flux) * (1.0f + 0.021f * flux);
}

/* ---- the ionosphere at a place ------------------------------------------------- */

/* cos^m(lat) times the cosine and sine of m longitudes, m = 0..3. */
static inline void lanes_at(const float *p, float *l)
{
    l[0] = 1.0f;
    l[1] = p[0], l[2] = p[1];
    l[3] = p[0] * p[0] - p[1] * p[1], l[4] = 2.0f * p[0] * p[1];
    l[5] = l[3] * p[0] - l[4] * p[1], l[6] = l[3] * p[1] + l[4] * p[0];
}

/* Harmonics of local time: 1, cos h, sin h, cos 2h .. sin 4h. They fade within
 * some degrees of a pole, where all hours meet; the fits were made so. */
static inline void hours_at(const hf_sky *k, const float *p, float *h)
{
    float inv = 1.0f / sqrtf(p[0] * p[0] + p[1] * p[1] + 0.0064f);
    h[0] = 1.0f;
    h[1] = (p[0] * k->ut_c - p[1] * k->ut_s) * inv;
    h[2] = (p[0] * k->ut_s + p[1] * k->ut_c) * inv;
}

static inline void harmonics(float *h)
{
    h[3] = h[1] * h[1] - h[2] * h[2], h[4] = 2.0f * h[1] * h[2];
    h[5] = h[3] * h[1] - h[4] * h[2], h[6] = h[3] * h[2] + h[4] * h[1];
    h[7] = h[3] * h[3] - h[4] * h[4], h[8] = 2.0f * h[3] * h[4];
}

typedef struct {
    float daily[16];          /* harmonics over the day: foF2 in 0..8, M(3000)F2 in 9..15 */
    float hour[9];            /* those of now */
    float gyro_z, gyro;       /* MHz: along the vertical at 100 km, whole at 300 km */
} place;

static void place_at(const hf_sky *k, const float *p, place *o)
{
    float lane[8], f[24], t[12], odd[16], s, w[42];
    int i, j, m;
    lanes_at(p, lane);
    lane[7] = 0.0f;
    for (j = 0; j < 24; j++)
        f[j] = field[0][j];
    for (i = 1; i < 8; i++)
        for (j = 0; j < 24; j++)
            f[j] = f[j] * p[2] + field[i][j];
    s = o->gyro_z = o->gyro = 0.0f;
    for (j = 0; j < 7; j++) {
        s += f[j] * lane[j];
        o->gyro_z += f[8 + j] * lane[j];
        o->gyro += f[16 + j] * lane[j];
    }
    o->gyro = maxf(o->gyro, 0.5f);
    s = clampf(s, -1.0f, 1.0f); /* sine of the modified dip latitude */
    t[0] = 1.0f, t[1] = s;
    for (i = 2; i < 12; i++)
        t[i] = 2.0f * s * t[i - 1] - t[i - 2];
    for (i = 0; i < 12; i++)
        w[i] = t[i];
    for (m = 1, j = 12; m < 4; m++)
        for (i = 0; i < 9 - 2 * m; i++, j += 2)
            w[j] = t[i] * lane[2 * m - 1], w[j + 1] = t[i] * lane[2 * m];
    for (j = 0; j < 16; j++)
        o->daily[j] = odd[j] = 0.0f;
    for (i = 0; i < 42; i += 2)
        for (j = 0; j < 16; j++) {
            o->daily[j] += w[i] * k->layer[i][j];
            odd[j] += w[i + 1] * k->layer[i + 1][j];
        }
    for (j = 0; j < 16; j++)
        o->daily[j] += odd[j];
    hours_at(k, p, o->hour);
    harmonics(o->hour);
}

static float fof2_at(const place *o, const float *h)
{
    const float *d = o->daily;
    return maxf(d[0] + d[1] * h[1] + d[2] * h[2] + d[3] * h[3] + d[4] * h[4] + d[5] * h[5] + d[6] * h[6] + d[7] * h[7] +
                    d[8] * h[8],
                0.8f);
}

static float m3000_at(const place *o, const float *h)
{
    const float *d = o->daily + 9;
    return clampf(d[0] + d[1] * h[1] + d[2] * h[2] + d[3] * h[3] + d[4] * h[4] + d[5] * h[5] + d[6] * h[6], 2.1f, 4.2f);
}

/* The lower layers at a point whose unit vector is p: foE, and the absorption
 * term of P.533 (without sunspots, frequency and slant). */
static inline void low_layers(const hf_sky *k, const float *p, float *foe, float *absorption)
{
    float z = p[2], q = z * z, coslat = sqrtf(maxf(1.0f - q, 0.0f)), sun = clampf(dot3(p, k->sun[0]), -1.0f, 1.0f);
    float low = maxf(sun, -0.2079f), t = z * k->season, noon, c, a, b, slant, day;
    /* P.1239 section 4. The softened cosine is its twilight and early night. */
    int tropics = coslat > 0.848048f;
    noon = maxf(z * k->sun[0][2] + coslat * sqrtf(1.0f - k->sun[0][2] * k->sun[0][2]), 0.173648f);
    slant = tropics ? -1.93f + 1.92f * coslat : 0.11f - 0.49f * coslat;
    c = tropics ? 23.0f + 116.0f * coslat : 92.0f + 35.0f * coslat;
    day = 0.103f * 0.693147181f * lg2(1.0f + ex2(14.0067f * sun));
    a = k->foe4 * c * ex2(slant * lg2(noon) + (coslat > 0.978148f ? 1.31f : 1.2f) * lg2(maxf(day, 1e-9f)));
    *foe = sqrtf(sqrtf(a + k->foe4_night));
    /* cos(0.881 chi), chi up to 102 degrees; the rest is the night's. */
    c = 0.1858503f + low * (0.8657529f + low * (-0.0728111f + low * (0.0303920f - low * 0.0093055f)));
    c = lg2(maxf(c, 0.0024f));
    a = 5.659f + t * (0.081f - 0.633f * q + 0.032f * t) + q * (1.554f - 1.464f * q);
    b = 1.548f + t * (0.393f - 0.655f * q - 0.257f * t) - q * (0.228f + 0.380f * q);
    *absorption = ex2(1.44269504f * a + b * c) + 7.0f;
}

/* ---- an end of the path -------------------------------------------------------- */

void hf_end_at(const hf_sky *k, const radio_pos *pos, int listens, hf_end *e)
{
    float a = (float)((double)(pos->lat < 0x80000000u ? pos->lat : 0x80000000u) * (TURN_D / 4294967296.0));
    double l = (double)pos->lon * (TURN_D / 4294967296.0);
    float s, c, sl, cl, up = 1.0f;
    if (l >= TURN_D / 2.0) {
        l -= TURN_D / 2.0;
        up = -1.0f;
    }
    sincos_pi(a, &s, &c);
    sincos_pi((float)l, &sl, &cl);
    s = maxf(s, 0.0f);
    e->at[0] = up * s * cl, e->at[1] = up * s * sl, e->at[2] = -c;
    e->lat = pos->lat, e->lon = pos->lon;
    e->alt_km = clampf((float)pos->alt_cm * 1e-5f, 0.0f, 100.0f);
    e->ground = pos->ground;
    e->fof2 = 0.0f;
    e->storm[0] = e->storm[1] = e->storm[2] = e->storm[3] = 0.0f;
    if (listens) {
        float lane[8], f[40], h[9], one = 0.0f, side = clampf(6.0f * e->at[2], -1.0f, 1.0f) * k->winter;
        place o;
        int i, j, t;
        place_at(k, e->at, &o);
        e->fof2 = fof2_at(&o, o.hour);
        lanes_at(e->at, lane);
        lane[7] = 0.0f;
        for (j = 0; j < 40; j++)
            f[j] = k->storm[7][j];
        for (i = 6; i >= 0; i--)
            for (j = 0; j < 40; j++)
                f[j] = f[j] * e->at[2] + k->storm[i][j];
        memcpy(h, o.hour, sizeof h);
        for (t = 0; t < 5; t++)
            for (j = 0; j < 7; j++)
                one += h[t] * lane[j] * f[t * 8 + j];
        one = clampf(one, 5.0f, 95.0f) / 50.0f; /* dB above kT0 at 1 MHz, over 50 */
        for (i = 0; i < 4; i++)
            for (t = 0; t < 5; t++)
                e->storm[i] += h[t] / 128.0f *
                               ((float)curve[i * 5 + t] + side * (float)curve[20 + i * 5 + t] +
                                one * ((float)curve[40 + i * 5 + t] + side * (float)curve[60 + i * 5 + t]));
    }
}

/* Outside noise: thunderstorms, the galaxy, and electric machines: P.372
 * section 5, rural around a ground station. In the air there is nobody but the
 * aircraft itself; no recommendation has its noise, and what P.372 gives for
 * the quietest places on the ground stands for it here. */
static float noise_db(const hf_end *e, float lf)
{
    float x = lf - 0.9f, f = from_db10(10.0f * lf);
    float storm = e->storm[0] + x * (e->storm[1] + x * (e->storm[2] + x * e->storm[3]));
    /* The galaxy comes in where a ray is steep enough to pass the F2 layer:
     * a cone over the zenith whose share of the sky is 1 - foF2 / f. */
    float open = ramp(1.0f - e->fof2 / f, 0.02f);
    float sum = from_db10(minf(storm, 120.0f)) + open * from_db10(52.0f - 23.0f * lf);
    sum += from_db10(e->ground ? 67.2f - 27.7f * lf : 53.6f - 28.6f * lf);
    return db10(sum);
}

/* ---- ground wave ---------------------------------------------------------------- */

/* Loss over that of free space. d_km between the ends; what counts is the way
 * beyond the horizons of raised ends, less so the longer the wave. */
static float ground_wave_db(const hf_end *a, const hf_end *b, float d, float sea, float f)
{
    float raised = 130.35f * (sqrtf(a->alt_km) + sqrtf(b->alt_km)), over, way, rate, bend, ends = 0.0f, at_sea, on_land;
    int i;
    way = d - 0.725f * raised * ex2(0.116f * lg2(f / 5.0f));
    way = raised > 20.0f ? 0.5f * (way + sqrtf(way * way + 900.0f)) : d;
    rate = 0.0179f * ex2(0.746f * lg2(f)), bend = 57.6f / f;
    at_sea = rate * (sqrtf(way * way + bend * bend) - bend);
    way = d - 0.948f * raised * ex2(0.0146f * lg2(f / 5.0f));
    way = raised > 20.0f ? 0.5f * (way + sqrtf(way * way + 900.0f)) : d;
    rate = 0.0861f * ex2(0.353f * lg2(f)), bend = 110.0f * ex2(-0.43f * lg2(f));
    over = rate * (sqrtf(way * way + bend * bend) - bend);
    /* An end close to dry ground, which is no mirror for a wave along it. */
    for (i = 0; i < 2; i++) {
        float h = (i ? b : a)->alt_km * 4.0f * f;
        ends += maxf(10.36f + 2.43f * lg2(f) - 2.0f * db10(1.0f + 32.7f / (maxf(d, 0.05f) * ex2(0.438f * lg2(f)))) -
                         db10(1.0f + h * h), 0.0f);
    }
    on_land = over + ends;
    return sea * at_sea + (1.0f - sea) * on_land;
}

/* ---- sky wave ------------------------------------------------------------------- */

/* What P.533 needs of an F2 control point. */
typedef struct {
    float fof2, m, b, span, near, gyro; /* near: 1 / C(3000 km); span: the longest hop, km */
} control;

/* P.533 eq. 4: how far a hop of a given length is towards the longest one. */
static inline float reach(float d, float span)
{
    float z = 1.0f - 2.0f * d / span;
    return 0.74f + z * (-0.591f + z * (-0.424f + z * (-0.090f + z * (0.088f + z * (0.181f + z * 0.096f)))));
}

static void control_at(const place *o, float foe, control *c)
{
    float x, s, unused, inv;
    c->fof2 = fof2_at(o, o->hour);
    c->m = m3000_at(o, o->hour);
    c->gyro = o->gyro;
    x = maxf(c->fof2 / foe, 2.0f);
    sincos_pi(7.854f / x - 1.9635f + 0.5f * PI_F, &unused, &s); /* s = -sin of the angle */
    c->b = c->m - 0.124f + (c->m * c->m - 4.0f) * (0.0215f - 0.005f * s);
    inv = 1.0f / (x * x);
    c->span = 4780.0f + (12610.0f + inv * (2140.0f + inv * (-49720.0f + inv * 688900.0f))) * (1.0f / c->b - 0.303f);
    c->span = clampf(c->span, 3000.0f, 4000.0f);
    c->near = 1.0f / reach(3000.0f, c->span);
}

/* P.533 eq. 3: the highest frequency that a hop of d km brings back. */
static float hop_muf(const control *c, float d)
{
    float to = minf(d, c->span);
    return (1.0f + reach(to, c->span) * c->near * (c->b - 1.0f)) * c->fof2 + 0.5f * c->gyro * (1.0f - to / c->span);
}

/* One hop of d km under a mirror at h km. */
typedef struct {
    float slant;       /* km, up and down */
    float up;          /* sine of the elevation at the ground */
    float cos_i;       /* cosine of the angle of incidence at 110 km */
    float foot;        /* km from an end to where it crosses 90 km */
} hop;

static void hop_at(float d, float h, hop *o)
{
    float a = d / (2.0f * EARTH_KM), q = a * a, s, c, x, len, across;
    s = a * (1.0f + q * (-0.16666667f + q * 8.3333333e-3f));       /* a <= 0.32 */
    c = q * (0.5f + q * (-4.1666667e-2f + q * 1.3888889e-3f));     /* 1 - cos */
    x = h - (EARTH_KM + h) * c;                                    /* of the mirror over the end's horizontal */
    across = (EARTH_KM + h) * s;
    len = sqrtf(x * x + across * across);
    o->slant = 2.0f * len;
    o->up = x / len;
    across /= len;
    q = across * (EARTH_KM / (EARTH_KM + 110.0f));
    o->cos_i = sqrtf(maxf(1.0f - q * q, 1e-4f));
    /* Straight up to 90 km: the angle at the earth's centre, by its sine. */
    q = across * (EARTH_KM / (EARTH_KM + 90.0f));
    o->foot = EARTH_KM * (across * sqrtf(maxf(1.0f - q * q, 0.0f)) - o->up * q);
}

/* A hop close to the horizon: P.533 stops at 3 degrees. */
static inline float grazing_db(float up)
{
    float below = maxf(3.0f - 57.29578f * up, 0.0f);
    return minf(6.0f * below * below, 200.0f);
}

typedef struct {
    float loss, absorption, shut; /* dB; shut: above the MUF, under the E layer */
    int hops;
} mode;

typedef struct {
    float a[3], u[3];     /* a point s radians on: a cos s + u sin s */
    float theta, d;       /* the whole path, radians and km */
    float f, lf;          /* MHz and its decimal logarithm */
    float sea;
    int samples;
    float foe[SAMPLES], absorption[SAMPLES];
    float gyro_z;         /* MHz, mean */
    float lh[2];          /* auroral and other loss for hops up to 2,500 km and longer */
    float free_db;        /* 32.45 + 20 log f */
} course;

static inline void point_at(const course *w, float s, float *p)
{
    float sn, cs;
    int i;
    sincos_pi(minf(s, PI_F), &sn, &cs);
    for (i = 0; i < 3; i++)
        p[i] = w->a[i] * cs + w->u[i] * sn;
}

static inline float sample(const course *w, const float *v, float km)
{
    float x = w->d > 1.0f ? clampf(km / w->d, 0.0f, 1.0f) * (float)(w->samples - 1) : 0.0f;
    int i = (int)x;
    i = i > w->samples - 2 ? w->samples - 2 : i;
    x -= (float)i;
    return v[i] + x * (v[i + 1] - v[i]);
}

/* Everything of a mode but what returns it: P.533 eq. 17 to 20. */
static void mode_loss(const hf_sky *k, const course *w, const hop *h, int hops, mode *m)
{
    float d = w->d / (float)hops, sum = 0.0f, foe = 0.0f, ratio, x, pen;
    float far = clampf((d - 2000.0f) / 1000.0f, 0.0f, 1.0f);
    int i, j;
    for (i = 0; i < hops; i++)
        for (j = 0; j < 2; j++) {
            float km = (float)i * d + (j ? d - h->foot : h->foot), a = sample(w, w->absorption, km);
            sum += a;
            foe += a * sample(w, w->foe, km);
        }
    ratio = w->f * h->cos_i * sum / foe;
    x = clampf(10.0f * ratio, 0.0f, 22.99f);
    i = (int)x;
    pen = 0.01f * ((float)penetration[i] + (x - (float)i) * ((float)penetration[i + (i < 23)] - (float)penetration[i]));
    x = w->f + w->gyro_z;
    m->hops = hops;
    m->absorption = 0.5f * sum * (1.0f + 0.0067f * k->ssn) * pen / (x * x * h->cos_i);
    m->loss = w->free_db + 2.0f * db10(h->slant * (float)hops) + m->absorption + LZ_DB +
              (float)(hops - 1) * (3.0f - 2.0f * w->sea) + w->lh[0] + far * (w->lh[1] - w->lh[0]) + grazing_db(h->up);
}

/* P.533's loss above the MUF starts with a step of 5 dB; here the step takes
 * from 5 % below to 5 % above it. */
static float above_muf_db(float x, float root, float far)
{
    float over = ramp(x - 1.0f, 0.02f), step = 1.0f / (1.0f + ex2(-72.0f * (x - 1.0f)));
    return (1.0f - far) * minf(root * sqrtf(over) + 5.0f * step, 60.0f) + far * minf(70.0f * over + 8.0f * step, 80.0f);
}

static void take(mode *best, float *power, const mode *m)
{
    *power += from_db10(100.0f - m->loss);
    if (m->loss < best->loss)
        *best = *m;
}

/* Hop by hop, P.533 section 5.2. */
static float hops_db(const hf_sky *k, const course *w, const place *middle, mode *best, float *muf)
{
    float d = w->d, power = 0.0f, foe_low, foe_high, height, layered, p[3];
    float far = clampf((d - 2500.0f) / 1000.0f, 0.0f, 1.0f);
    control c[2];
    place o;
    hop h;
    mode m;
    int i, n, two;
    *muf = 0.0f;
    foe_low = sample(w, w->foe, d < 2000.0f ? 0.5f * d : 1000.0f);
    foe_high = sample(w, w->foe, d < 2000.0f ? 0.5f * d : d - 1000.0f);
    if (foe_low > foe_high) {
        float t = foe_low;
        foe_low = foe_high, foe_high = t;
    }
    /* E layer. */
    if (d < 5000.0f)
        for (n = 1 + (int)(d / 2200.0f), i = 0; i < MODES_E && n <= 3; n++, i++) {
            float top;
            hop_at(d / (float)n, E_KM, &h);
            top = foe_low / h.cos_i;
            mode_loss(k, w, &h, n, &m);
            m.shut = above_muf_db(w->f / top, 46.0f, 0.0f) + 0.05f * maxf(d - 4000.0f, 0.0f);
            m.loss += m.shut;
            take(best, &power, &m);
            if (h.up > 0.052f)
                *muf = maxf(*muf, top);
        }
    /* F2 layer: the control point is the middle of the path, on a longer path
     * the middle of the first and of the last hop. P.533 has those at 1,000 to
     * 2,000 km from the ends, by the number of hops; without its steps, 1,500. */
    n = 1 + (int)(d / 4000.0f);
    two = d > 3000.0f;
    for (i = 0; i <= two; i++) {
        float at = two ? (i ? d - 1500.0f : 1500.0f) : 0.5f * d, foe = sample(w, w->foe, at);
        if (two) {
            point_at(w, at / EARTH_KM, p);
            place_at(k, p, &o);
        }
        control_at(two ? &o : middle, foe, &c[i]);
    }
    /* P.533 has no screening over 4,000 km: hops by E and F2 in turn. */
    layered = clampf(8.0f - 0.002f * d, 0.0f, 1.0f);
    height = minf(1490.0f / (two ? 0.5f * (c[0].m + c[1].m) : c[0].m) - 176.0f, 500.0f);
    for (i = 0; i < MODES_F2; n++, i++) {
        float top, screen;
        hop_at(d / (float)n, height, &h);
        top = hop_muf(&c[0], d / (float)n);
        if (two)
            top = minf(top, hop_muf(&c[1], d / (float)n));
        mode_loss(k, w, &h, n, &m);
        /* The E layer below turns back what would come up to F2. */
        screen = minf(db10(1.0f + ex2(minf(40.0f * lg2(1.05f * foe_high / (h.cos_i * w->f)), 40.0f))), 80.0f);
        m.shut = above_muf_db(w->f / top, 36.0f, far) + screen * layered;
        m.loss += m.shut;
        take(best, &power, &m);
        if (h.up > 0.052f)
            *muf = maxf(*muf, top);
    }
    return 100.0f - db10(maxf(power, 1e-36f));
}

/* The MUF of a hop of 2,000 to 4,000 km as P.533 section 5.3 has it. */
static float far_muf(const place *o, const float *hour, float reduce)
{
    float zero = fof2_at(o, hour) + 0.5f * o->gyro;
    return zero + (fof2_at(o, hour) * 1.1f * m3000_at(o, hour) - zero) * reduce;
}

/* P.533 section 5.3, for paths of many hops: between a lower and an upper
 * limit of frequency, fL by absorption and fM by the control points' MUF. */
static float long_db(const hf_sky *k, const course *w, mode *best, float *muf)
{
    static const float early[4][2] = {{0.7071068f, 0.7071068f}, {0.3826834f, 0.9238795f}, {0.0f, 1.0f},
                                      {0.9238795f, -0.3826834f}}; /* cosine and sine of 3:00, 4:30, 6:00, 22:30 */
    float d = w->d, upper = 1e9f, gyro = 0.0f, lower = 0.0f, night, slant, focus, reduce, f0, quiet;
    float x, y, z, e0, gain, cos_i;
    float sn[CROSSINGS], cs[CROSSINGS];
    /* P.533 takes the fewest hops up to 3,224 km (3 degrees) for fM and 3,000
     * km for fL; these are the means of such numbers, without the steps. */
    float nm = d / 3224.0f + 0.5f, nl = d / 3000.0f + 0.5f, dm = d / nm, p[3], anomaly;
    int i, j, t;
    hop h;
    reduce = dm * (29.1996869e-6f + dm * (87.4376852e-9f + dm * (22.0776942e-12f + dm * (102.342991e-15f +
             dm * (-92.4986989e-18f + dm * (25.8520202e-21f - dm * 2.40074637e-24f))))));
    *muf = 1e9f;
    for (i = 0; i < 2; i++) {
        float s = 0.5f / nm, now, noon, least = 1e9f, north, across, ratio, factor, hour[9];
        place o;
        point_at(w, (i ? 1.0f - s : s) * w->theta, p);
        place_at(k, p, &o);
        gyro += 0.5f * o.gyro;
        memcpy(hour, o.hour, sizeof hour);
        now = far_muf(&o, hour, reduce);
        for (j = 0; j < 4; j++) {
            hour[1] = early[j][0], hour[2] = early[j][1];
            harmonics(hour);
            least = minf(least, far_muf(&o, hour, reduce));
        }
        hour[1] = -1.0f, hour[2] = 0.0f;
        harmonics(hour);
        noon = far_muf(&o, hour, reduce);
        least = minf(minf(least, now), noon);
        /* The path's direction in its middle, 0 for east and west, 1 for north and south. */
        {
            float s2, c2, mid;
            sincos_pi(0.5f * w->theta, &s2, &c2);
            mid = w->a[2] * c2 + w->u[2] * s2;
            /* Across a pole every way is north and south. */
            north = (fabsf(w->u[2] * c2 - w->a[2] * s2) + 0.01f) / (sqrtf(maxf(1.0f - mid * mid, 0.0f)) + 0.01f);
        }
        across = asinf(clampf(north, 0.0f, 1.0f)) * 0.636619772f;
        ratio = noon / now;
        factor = 1.2f + (0.1f + 0.1f * across) / ratio + (1.2f - across) * (ex2(lg2(ratio) * 0.333333333f) - 1.0f) +
                 (0.6f - 0.2f * across) * (least / noon) * (least / noon);
        upper = minf(upper, factor * now);
        *muf = minf(*muf, now);
    }
    hop_at(dm, 300.0f, &h);
    slant = h.slant * nm;
    hop_at(d / nl, 300.0f, &h);
    x = sqrtf(maxf(1.0f - h.up * h.up, 0.0f)) * (EARTH_KM / (EARTH_KM + 90.0f));
    cos_i = sqrtf(maxf(1.0f - x * x, 1e-4f));
    /* The sun on the D layer, now and up to three hours back: it takes the
     * evening to clear. */
    point_at(w, 0.5f * w->theta, p);
    x = fabsf(p[2]);
    x = x > 0.5f ? 57.29578f * asinf(minf(x, 1.0f)) : 0.0f;
    anomaly = maxf(-k->season * (p[2] < 0.0f ? -1.0f : 1.0f), 0.0f);
    anomaly = 1.0f + 0.3f * anomaly * anomaly * maxf(1.0f - fabsf(x - 60.0f) / 30.0f, 0.0f);
    night = sqrtf(d / 3000.0f);
    quiet = 1.0f / (cos_i * 0.693147181f * lg2(9.5e6f / slant));
    for (i = 0; i < CROSSINGS; i++)
        sincos_pi(minf(w->theta * ((float)i + 0.5f) / (float)CROSSINGS, PI_F), &sn[i], &cs[i]);
    for (t = 0; t < 4; t++) {
        static const float fade[4] = {1.0f, 0.7945f, 0.6312f, 0.5015f};
        float a = dot3(w->a, k->sun[t]), u = dot3(w->u, k->sun[t]), sum = 0.0f, limit;
        for (i = 0; i < CROSSINGS; i++)
            sum += sqrtf(maxf(a * cs[i] + u * sn[i], 0.0f));
        sum *= 2.0f * nl / (float)CROSSINGS;
        limit = (5.3f * sqrtf((1.0f + 0.009f * k->ssn) * sum * quiet) - gyro) * anomaly * fade[t];
        lower = maxf(lower, limit);
    }
    lower = maxf(lower, night);
    f0 = w->f + gyro, x = lower + gyro, y = upper + gyro;
    x *= x, y *= y, f0 *= f0;
    e0 = 139.6f - 2.0f * db10(slant);
    gain = y / (y + x);
    z = sinf(clampf(d / EARTH_KM, 0.0f, PI_F));
    focus = minf(db10(d / (EARTH_KM * maxf(z, 1e-4f))), 15.0f);
    best->hops = (int)(nm + 0.5f);
    best->absorption = e0 * gain * x / f0;
    best->shut = e0 * gain * f0 / y;
    best->loss = minf(166.6f + 20.0f * w->lf - e0 + best->absorption + best->shut - focus - 0.17f, NO_PATH_DB);
    return best->loss;
}

/* P.533 table 2 at the middle of the path. */
static void aurora_db(const hf_sky *k, course *w)
{
    static const float pole[3] = {0.0740394f, -0.1851102f, 0.9799247f}; /* 78.5 N 68.2 W */
    float p[3], h[3], x, lat, hour, season[3], s;
    int i, j, g, t0, t1;
    w->lh[0] = w->lh[1] = 0.0f;
    point_at(w, 0.5f * w->theta, p);
    x = fabsf(dot3(p, pole));
    if (x < 0.6427876f) /* 40 degrees */
        return;
    lat = (57.29578f * asinf(minf(x, 1.0f)) - 40.0f) / 5.0f;
    i = (int)lat;
    i = i > 8 ? 8 : i;
    x = minf(lat, 9.0f) - (float)i;
    lat = 0.01f * ((float)aurora_lat[i] + x * ((float)aurora_lat[i + 1] - (float)aurora_lat[i]));
    hours_at(k, p, h);
    hour = atan2f(h[2], h[1]) * (12.0f / PI_F); /* -12..12 */
    hour = (hour < 0.0f ? hour + 24.0f : hour) / 3.0f + 8.0f - 2.5f / 3.0f;
    t0 = (int)hour;
    x = hour - (float)t0;
    t1 = (t0 + 1) & 7, t0 &= 7;
    s = p[2] < 0.0f ? -k->season : k->season;
    season[0] = maxf(-s, 0.0f), season[2] = maxf(s, 0.0f), season[1] = 1.0f - fabsf(s);
    /* Near a pole of the earth the hour means less and less. */
    s = sqrtf(h[1] * h[1] + h[2] * h[2]);
    for (j = 0; j < 2; j++)
        for (g = 0; g < 3; g++) {
            const uint8_t *v = aurora_time[j][g];
            float mean = 0.0f, now = (1.0f - x) * (float)v[t0] + x * (float)v[t1];
            for (i = 0; i < 8; i++)
                mean += 0.125f * (float)v[i];
            w->lh[j] += 0.1f * lat * season[g] * (mean + s * (now - mean));
        }
}

/* ---- a path ---------------------------------------------------------------------- */

void hf_between(const hf_sky *k, const hf_end *tx, const hf_end *rx, double dist_km, float sea, float freq_mhz,
                hf_result *out)
{
    /* The same end first either way: the loss is the same to the last bit. */
    int turn = tx->lat > rx->lat || (tx->lat == rx->lat && tx->lon > rx->lon);
    const hf_end *a = turn ? rx : tx, *b = turn ? tx : rx;
    float len, c, p[3], ground, sky = NO_PATH_DB, muf = 0.0f, total, d;
    course w;
    mode best = {NO_PATH_DB, 0.0f, 0.0f, 0}, far = {NO_PATH_DB, 0.0f, 0.0f, 0};
    place o;
    int i;

    w.f = clampf(freq_mhz, 2.0f, 30.0f);
    w.lf = 0.301029996f * lg2(w.f);
    w.sea = clampf(sea, 0.0f, 1.0f);
    w.free_db = 32.45f + 20.0f * w.lf;
    d = w.d = clampf((float)dist_km, 0.0f, 20015.0f);
    w.theta = d / EARTH_KM;
    c = dot3(a->at, b->at);
    for (i = 0; i < 3; i++) {
        w.a[i] = a->at[i];
        w.u[i] = b->at[i] - c * a->at[i];
    }
    len = dot3(w.u, w.u);
    if (len < 1e-9f) { /* one place, or its antipode, where every way is as short: over a pole */
        c = a->at[2];
        for (i = 0; i < 3; i++)
            w.u[i] = -c * a->at[i];
        w.u[2] += 1.0f;
        len = dot3(w.u, w.u);
        if (len < 1e-9f)
            w.u[0] = 1.0f, w.u[1] = w.u[2] = 0.0f, len = 1.0f;
    }
    len = 1.0f / sqrtf(len);
    for (i = 0; i < 3; i++)
        w.u[i] *= len;

    if (d <= 9000.0f) {
        float dc, ds, s = 0.0f, e = 1.0f;
        w.samples = d < 4500.0f ? 5 : SAMPLES;
        sincos_pi(w.theta / (float)(w.samples - 1), &ds, &dc);
        for (i = 0; i < w.samples; i++) {
            float t;
            p[0] = w.a[0] * e + w.u[0] * s, p[1] = w.a[1] * e + w.u[1] * s, p[2] = w.a[2] * e + w.u[2] * s;
            low_layers(k, p, &w.foe[i], &w.absorption[i]);
            t = e * dc - s * ds;
            s = s * dc + e * ds;
            e = t;
        }
        point_at(&w, 0.5f * w.theta, p);
        place_at(k, p, &o);
        w.gyro_z = fabsf(o.gyro_z);
        aurora_db(k, &w);
        sky = hops_db(k, &w, &o, &best, &muf);
    }
    if (d > 7000.0f) {
        float other;
        float x = long_db(k, &w, &far, &other);
        if (d <= 9000.0f) { /* P.533 eq. 42 */
            float y = (d - 7000.0f) / 2000.0f;
            sky = -10.0f * db10((1.0f - y) * from_db10(-0.1f * sky) + y * from_db10(-0.1f * x));
            if (y > 0.5f)
                best = far;
        } else {
            sky = x;
            muf = other;
            best = far;
        }
    }

    c = a->alt_km - b->alt_km;
    ground = w.free_db + db10(maxf(d * d + c * c, 0.0025f)) + ground_wave_db(a, b, d, w.sea, w.f);
    total = 100.0f - db10(from_db10(100.0f - ground) + from_db10(100.0f - sky) + 1e-36f);
    out->loss_db = clampf(total, 0.0f, NO_PATH_DB);
    out->noise_fa_db = noise_db(rx, w.lf);
    out->muf_mhz = muf;
    out->hops = ground < sky ? 0 : (uint8_t)best.hops;
    out->absorption_db = ground < sky ? 0.0f : best.absorption;
    out->why = RADIO_HEARD;
    if (best.shut > 10.0f && best.shut > best.absorption)
        out->why = RADIO_SKIP;
    else if (best.absorption > 10.0f)
        out->why = RADIO_ABSORBED;
}

void hf_path(const radio_env *env, const radio_pos *tx, const radio_pos *rx, double dist_km, float sea, float freq_mhz,
             hf_result *out)
{
    hf_sky sky;
    hf_end a, b;
    hf_sky_at(env, &sky);
    hf_end_at(&sky, tx, 0, &a);
    hf_end_at(&sky, rx, 1, &b);
    hf_between(&sky, &a, &b, dist_km, sea, freq_mhz, out);
}

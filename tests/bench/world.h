/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The synthetic network both benchmarks use: pilots bunched around hub
 * airports and strung along the routes between them. Deterministic. */
#ifndef OPENFSD_BENCH_WORLD_H
#define OPENFSD_BENCH_WORLD_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>

/* ---- deterministic random numbers ----------------------------------------- */

static uint64_t rng_state = 0x9e3779b97f4a7c15u;

static uint64_t rnd(void)
{
    uint64_t x = rng_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    rng_state = x;
    return x * 0x2545f4914f6cdd1du;
}

static double uniform(void) { return (double)(rnd() >> 11) / 9007199254740992.0; }

/* Roughly normal: the sum of four uniforms, scaled to unit variance. */
static double gauss(void) { return (uniform() + uniform() + uniform() + uniform() - 2.0) * 1.7320508; }

typedef struct {
    double lat, lon;
} hub;

/* Busy airports, busiest first; traffic is spread over them by a power law. */
static const hub HUBS[] = {
    {51.47, -0.45},  {40.64, -73.78},  {50.03, 8.57},    {33.94, -118.41}, {52.31, 4.76},   {49.01, 2.55},
    {41.98, -87.90}, {33.64, -84.43},  {40.47, -3.56},   {48.35, 11.79},   {47.46, 8.55},   {41.30, 2.08},
    {41.80, 12.24},  {45.63, 8.72},    {55.62, 12.65},   {59.65, 17.92},   {60.19, 11.10},  {60.32, 24.96},
    {53.42, -6.27},  {55.95, -3.37},   {25.25, 55.36},   {1.36, 103.99},   {22.31, 113.91}, {35.55, 139.78},
    {37.46, 126.44}, {-33.95, 151.18}, {-37.67, 144.84}, {-23.43, -46.47}, {19.44, -99.07}, {43.68, -79.63},
    {49.19, -123.18}, {47.45, -122.31}, {37.62, -122.38}, {32.90, -97.04}, {39.86, -104.67}, {25.79, -80.29},
    {42.36, -71.01}, {38.85, -77.04},  {64.13, -21.94},  {-26.14, 28.25},  {30.12, 31.41},  {41.26, 28.74},
    {55.97, 37.41},  {28.57, 77.10},   {13.69, 100.75},  {-37.01, 174.79}, {21.32, -157.92}, {61.17, -150.00},
    {69.68, 18.92},  {-77.85, 166.67}, {-17.55, -149.61}, {78.25, 15.47}};
#define N_HUBS (sizeof HUBS / sizeof HUBS[0])

static double hub_cdf[N_HUBS];

static void hubs_init(void)
{
    double sum = 0;
    size_t i;
    for (i = 0; i < N_HUBS; i++) {
        sum += 1.0 / pow((double)i + 1.0, 0.8);
        hub_cdf[i] = sum;
    }
    for (i = 0; i < N_HUBS; i++)
        hub_cdf[i] /= sum;
}

static const hub *pick_hub(void)
{
    double u = uniform();
    size_t i;
    for (i = 0; i < N_HUBS - 1u; i++)
        if (u <= hub_cdf[i])
            break;
    return &HUBS[i];
}

static double clamp_lat(double lat) { return lat > 89.9 ? 89.9 : lat < -89.9 ? -89.9 : lat; }

static double wrap_lon(double lon)
{
    while (lon > 180.0)
        lon -= 360.0;
    while (lon < -180.0)
        lon += 360.0;
    return lon;
}

static void near_hub(const hub *h, double sigma_deg, double *lat, double *lon)
{
    double c = cos(h->lat * 3.14159265358979323846 / 180.0);
    *lat = clamp_lat(h->lat + gauss() * sigma_deg);
    *lon = wrap_lon(h->lon + gauss() * sigma_deg / (c > 0.05 ? c : 0.05));
}

static void en_route(double *lat, double *lon)
{
    const hub *a = pick_hub(), *b = pick_hub();
    double t = uniform(), dlon = b->lon - a->lon;
    if (dlon > 180.0)
        dlon -= 360.0;
    if (dlon < -180.0)
        dlon += 360.0;
    *lat = clamp_lat(a->lat + (b->lat - a->lat) * t + gauss() * 0.3);
    *lon = wrap_lon(a->lon + dlon * t + gauss() * 0.3);
}

#endif

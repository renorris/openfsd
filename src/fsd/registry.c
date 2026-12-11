/* Registry: callsign hash, a 1-degree grid of pilots, and a list of ATC.
 *
 * "In range" keeps main's rule: two clients see each other when their
 * visibility boxes (center +/- range, in degrees) intersect. Unlike main's
 * R-tree, longitude overlap wraps at the antimeridian.
 *
 * Pilots dominate the population and share one visibility range, so they
 * live in the grid; a query scans only the cells that can intersect. ATC are
 * few and have large, varied ranges, so they are scanned linearly.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "fsd/internal.h"

#define HASH_BUCKETS 4096u
#define GRID_LAT 180
#define GRID_LON 360
#define EARTH_RADIUS_M 6371000.0
#define PI 3.14159265358979323846
#define DEG2RAD (PI / 180.0)
#define M_PER_DEG_LAT (PI * EARTH_RADIUS_M / 180.0)

struct registry {
    session *buckets[HASH_BUCKETS];
    session *cells[GRID_LAT * GRID_LON];
    session *atc;
    session *list;
    size_t count;
    double pilot_range_m; /* largest pilot range ever registered */
    uint32_t seed;        /* per-process hash key: callsigns can't be picked to collide */
    unsigned stamp;       /* visit de-duplication across multiple centres */
};

registry *registry_new(double pilot_range_m)
{
    registry *r = calloc(1, sizeof *r);
    unsigned char k[4];
    if (r == NULL)
        return NULL;
    r->pilot_range_m = pilot_range_m;
    if (crypto_random(k, sizeof k) == 0)
        r->seed = (uint32_t)k[0] | (uint32_t)k[1] << 8 | (uint32_t)k[2] << 16 | (uint32_t)k[3] << 24;
    return r;
}

void registry_free(registry *r) { free(r); }
size_t registry_count(const registry *r) { return r->count; }
double registry_max_pilot_range(const registry *r) { return r->pilot_range_m; }

static unsigned hash_cs(const registry *r, slice cs)
{
    uint32_t h = 2166136261u ^ r->seed;
    size_t i;
    for (i = 0; i < cs.n; i++)
        h = (h ^ (unsigned char)cs.p[i]) * 16777619u;
    h ^= h >> 16; /* FNV's low bits depend only on low bits: mix the high ones in */
    h *= 0x7feb352du;
    h ^= h >> 15;
    return (unsigned)(h % HASH_BUCKETS);
}

static int cell_of(double lat, double lon)
{
    int la = (int)floor(lat + 90.0), lo;
    double l = fmod(lon + 180.0, 360.0);
    if (l < 0)
        l += 360.0;
    lo = (int)floor(l);
    if (la < 0) la = 0;
    if (la >= GRID_LAT) la = GRID_LAT - 1;
    if (lo >= GRID_LON) lo = GRID_LON - 1;
    return la * GRID_LON + lo;
}

static void cell_insert(registry *r, session *s)
{
    int c = cell_of(s->lat, s->lon);
    s->cell = c;
    s->cell_prev = NULL;
    s->cell_next = r->cells[c];
    if (r->cells[c])
        r->cells[c]->cell_prev = s;
    r->cells[c] = s;
}

static void cell_remove(registry *r, session *s)
{
    if (s->cell < 0)
        return;
    if (s->cell_prev)
        s->cell_prev->cell_next = s->cell_next;
    else
        r->cells[s->cell] = s->cell_next;
    if (s->cell_next)
        s->cell_next->cell_prev = s->cell_prev;
    s->cell = -1;
    s->cell_prev = s->cell_next = NULL;
}

session *registry_find(registry *r, slice cs)
{
    session *s;
    for (s = r->buckets[hash_cs(r, cs)]; s; s = s->hash_next)
        if (s->callsign_len == cs.n && memcmp(s->callsign, cs.p, cs.n) == 0)
            return s;
    return NULL;
}

int registry_add(registry *r, session *s)
{
    slice cs = slice_make(s->callsign, s->callsign_len);
    unsigned b = hash_cs(r, cs);
    if (registry_find(r, cs))
        return -1;
    s->hash_next = r->buckets[b];
    r->buckets[b] = s;
    s->reg_prev = NULL;
    s->reg_next = r->list;
    if (r->list)
        r->list->reg_prev = s;
    r->list = s;
    s->cell = -1;
    if (s->is_atc) {
        s->atc_prev = NULL;
        s->atc_next = r->atc;
        if (r->atc)
            r->atc->atc_prev = s;
        r->atc = s;
    } else {
        if (s->range_m > r->pilot_range_m)
            r->pilot_range_m = s->range_m;
        cell_insert(r, s);
    }
    s->registered = 1;
    r->count++;
    return 0;
}

void registry_remove(registry *r, session *s)
{
    session **pp;
    if (!s->registered)
        return;
    for (pp = &r->buckets[hash_cs(r, slice_make(s->callsign, s->callsign_len))]; *pp; pp = &(*pp)->hash_next) {
        if (*pp == s) {
            *pp = s->hash_next;
            break;
        }
    }
    if (s->reg_prev)
        s->reg_prev->reg_next = s->reg_next;
    else
        r->list = s->reg_next;
    if (s->reg_next)
        s->reg_next->reg_prev = s->reg_prev;
    if (s->is_atc) {
        if (s->atc_prev)
            s->atc_prev->atc_next = s->atc_next;
        else
            r->atc = s->atc_next;
        if (s->atc_next)
            s->atc_next->atc_prev = s->atc_prev;
    } else {
        cell_remove(r, s);
    }
    s->registered = 0;
    r->count--;
}

void registry_update_position(registry *r, session *s, double lat, double lon, double range_m)
{
    int moved = s->registered && !s->is_atc && cell_of(lat, lon) != s->cell;
    if (moved)
        cell_remove(r, s);
    s->lat = lat;
    s->lon = lon;
    s->range_m = range_m;
    if (!s->is_atc && range_m > r->pilot_range_m)
        r->pilot_range_m = range_m;
    if (moved)
        cell_insert(r, s);
}

/* Half-extents of a visibility box in degrees. */
static double box_dlat(double range_m) { return range_m / M_PER_DEG_LAT; }
static double box_dlon(double lat, double range_m)
{
    double c = cos(lat * DEG2RAD);
    double d = c > 1e-9 ? range_m / (M_PER_DEG_LAT * c) : 360.0;
    return d > 180.0 ? 180.0 : d;
}

static double lon_gap(double a, double b)
{
    double d = fmod(fabs(a - b), 360.0);
    return d > 180.0 ? 360.0 - d : d;
}

/* A session's visibility centres: primary plus valid secondaries. */
static int centers(const session *s, double *lat, double *lon)
{
    int n = 1, i;
    lat[0] = s->lat;
    lon[0] = s->lon;
    for (i = 0; i < FSD_MAX_SEC_CENTERS; i++) {
        if (s->sec_valid[i]) {
            lat[n] = s->sec_lat[i];
            lon[n] = s->sec_lon[i];
            n++;
        }
    }
    return n;
}

static int box_pair(double alat, double alon, double ar, double blat, double blon, double br)
{
    if (fabs(alat - blat) > box_dlat(ar) + box_dlat(br))
        return 0;
    return lon_gap(alon, blon) <= box_dlon(alat, ar) + box_dlon(blat, br);
}

static int boxes_intersect(const session *a, const session *b)
{
    double alat[1 + FSD_MAX_SEC_CENTERS], alon[1 + FSD_MAX_SEC_CENTERS];
    double blat[1 + FSD_MAX_SEC_CENTERS], blon[1 + FSD_MAX_SEC_CENTERS];
    int na = centers(a, alat, alon), nb = centers(b, blat, blon), i, j;
    for (i = 0; i < na; i++)
        for (j = 0; j < nb; j++)
            if (box_pair(alat[i], alon[i], a->range_m, blat[j], blon[j], b->range_m))
                return 1;
    return 0;
}

static void scan_cells(registry *r, session *from, double clat, double clon, visit_fn fn, void *ctx)
{
    session *s, *next;
    double dlat, lat_lo, lat_hi, max_abs, dlon;
    int la0, la1, la, lo, span, k;
    dlat = box_dlat(from->range_m) + box_dlat(r->pilot_range_m);
    lat_lo = clat - dlat;
    lat_hi = clat + dlat;
    max_abs = fabs(lat_lo) > fabs(lat_hi) ? fabs(lat_lo) : fabs(lat_hi);
    if (max_abs > 90.0)
        max_abs = 90.0;
    dlon = box_dlon(clat, from->range_m) + box_dlon(max_abs, r->pilot_range_m);
    la0 = (int)floor(lat_lo + 90.0);
    la1 = (int)floor(lat_hi + 90.0);
    if (la0 < 0) la0 = 0;
    if (la1 >= GRID_LAT) la1 = GRID_LAT - 1;
    if (dlon >= 180.0) {
        lo = 0;
        span = GRID_LON;
    } else {
        double l = fmod(clon - dlon + 180.0, 360.0);
        if (l < 0)
            l += 360.0;
        lo = (int)floor(l);
        span = (int)ceil(2.0 * dlon) + 2;
        if (span > GRID_LON)
            span = GRID_LON;
    }
    for (la = la0; la <= la1; la++) {
        for (k = 0; k < span; k++) {
            int c = la * GRID_LON + (lo + k) % GRID_LON;
            for (s = r->cells[c]; s; s = next) {
                next = s->cell_next;
                if (s == from || s->visit_stamp == r->stamp)
                    continue;
                if (box_pair(clat, clon, from->range_m, s->lat, s->lon, s->range_m)) {
                    s->visit_stamp = r->stamp;
                    fn(from, s, ctx);
                }
            }
        }
    }
}

void registry_each_in_range(registry *r, session *from, visit_fn fn, void *ctx)
{
    double clat[1 + FSD_MAX_SEC_CENTERS], clon[1 + FSD_MAX_SEC_CENTERS];
    session *s, *next;
    int n, i;

    r->stamp++;
    if (r->stamp == 0)
        r->stamp = 1;

    /* ATC: linear scan. */
    for (s = r->atc; s; s = next) {
        next = s->atc_next;
        if (s != from && boxes_intersect(from, s))
            fn(from, s, ctx);
    }
    /* Pilots: scan the grid around each of the sender's centres. */
    n = centers(from, clat, clon);
    for (i = 0; i < n; i++)
        scan_cells(r, from, clat[i], clon[i], fn, ctx);
}

void registry_each(registry *r, session *from, visit_fn fn, void *ctx)
{
    session *s, *next;
    for (s = r->list; s; s = next) {
        next = s->reg_next;
        if (s != from)
            fn(from, s, ctx);
    }
}

double geo_distance_m(double lat1, double lon1, double lat2, double lon2)
{
    double dlat = (lat2 - lat1) * DEG2RAD, dlon = (lon2 - lon1) * DEG2RAD;
    double a = sin(dlat / 2) * sin(dlat / 2) +
               cos(lat1 * DEG2RAD) * cos(lat2 * DEG2RAD) * sin(dlon / 2) * sin(dlon / 2);
    return EARTH_RADIUS_M * 2.0 * atan2(sqrt(a), sqrt(1.0 - a));
}

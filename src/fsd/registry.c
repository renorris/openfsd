/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Registry: who is online, and who is in range of whom.
 *
 * "In range" keeps main's rule: two clients see each other when their
 * visibility boxes (centre +/- range, in degrees) intersect. A controller
 * may have secondary centres; any pair of boxes counts. Longitude wraps at
 * the antimeridian.
 *
 * Every ranged packet asks "which clients' boxes touch mine", so that query
 * is built to cost about as much as its answer:
 *
 * Coordinates are 32-bit binary angles (2^32 units per turn, about 9 mm).
 * Longitude wraps by integer overflow, a cell number is a shift, and the
 * box half-extents (which need a cosine) are computed once, when a client
 * moves, not once per pair per packet.
 *
 * Boxes differ a thousandfold in size (a pilot's 50 nm, an oceanic
 * controller's 1500 nm, anything at the poles), so each box centre is filed
 * in a hierarchy of grids by size: level k has cells of 1.4 degrees * 2^k
 * and holds the boxes no larger than one of its cells. A query visits, per
 * level, only the cells within its own extent plus the largest extent filed
 * there: a handful, whatever the mix of sizes. Pilots and controllers have a
 * hierarchy each, so a packet for controllers only never looks at pilots.
 *
 * A cell is a packed structure of arrays (latitudes, longitudes, extents,
 * owners), scanned 4 or 8 entries at a time with NEON, SSE2 or AVX2 and no
 * branch per entry. One bit per cell marks the occupied ones, so a large
 * box over empty ocean skips 64 cells per word.
 *
 * Nothing here is quadratic in clients or in memory: a client costs one
 * slot plus 20 bytes per centre, a move within a cell is four stores, and a
 * move between cells is a swap-remove and an append.
 *
 * Visitors must not add, remove or move clients (sess_send does none).
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "fsd/internal.h"

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#define HAVE_NEON 1
#endif
#if defined(__x86_64__) || defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#define HAVE_SSE2 1
#if (defined(__GNUC__) || defined(__clang__)) && defined(__x86_64__)
#include <immintrin.h>
#define HAVE_AVX2 1 /* compiled in; used only if the processor has it */
#endif
#endif

#define EARTH_RADIUS_M 6371000.0
#define PI 3.14159265358979323846
#define DEG2RAD (PI / 180.0)
#define M_PER_DEG_LAT (PI * EARTH_RADIUS_M / 180.0)

#define BAM_PER_DEG (4294967296.0 / 360.0)
#define BAM_HALF_TURN 0x80000000u
/* Largest extent and largest distance compared. Two extents then add
 * without overflow, and an extent of half a turn covers every longitude. */
#define EXT_MAX 0x7fffffffu

#define NCENT (1 + FSD_MAX_SEC_CENTERS)
#define NLEV 8        /* cells from 1.40625 degrees up to half a turn */
#define BASE_SHIFT 24 /* log2 of the level-0 cell size in binary angles */
#define MIN_CELL_CAP 8u
#define SCAN_CHUNK 256u
#define NO_SLOT 0xffffffffu

/* An entry's owner: slot, which of its centres, and the slot's REG_ flags. */
#define REF_FLAGS 0xfu
#define REF_CENTRE(ref) (((ref) >> 4) & 0xfu)
#define REF_SLOT(ref) ((ref) >> 8)
#define MAX_SLOTS 0x00ffffffu

/* Fields of a cell block, each `cap` words long. */
enum { F_LAT, F_LON, F_DLAT, F_DLON, F_REF, NFIELDS };

typedef struct {
    uint32_t lat, lon;   /* centre */
    uint32_t dlat, dlon; /* half-extents, at most EXT_MAX */
} box;

typedef struct {
    uint32_t *v; /* NFIELDS arrays of cap words; unused words are zero or stale */
    uint32_t n, cap;
} cell;

typedef struct {
    cell *cells;       /* ny rows of nx, allocated when first used */
    uint64_t *occ;     /* ny rows of wpr words: bit set = cell not empty */
    uint32_t n, nvel;  /* entries, and those of protocol-101 clients */
    uint32_t max_dlat, max_dlon; /* at least the largest extents filed here */
    unsigned shift, nx, ny, wpr;
} level;

typedef struct {
    level lv[NLEV];
} grid;

/* Where one centre of a client is filed. */
typedef struct {
    uint32_t cell, pos;
    unsigned char level, used;
} loc;

typedef struct {
    session *s; /* NULL = free */
    uint32_t stamp;
    uint32_t flags;
    /* registry_set_point: where the client is, for distance tiers. Read
     * with the stamp, so it costs no extra cache miss per hit. */
    uint32_t plat, plon; /* binary angles, as box centres */
    int32_t palt_ft;
} slot_hot;

typedef struct {
    loc c[NCENT];
    uint32_t next_free;
} slot_cold;

typedef struct {
    uint32_t hash;
    uint32_t slot1; /* slot + 1; 0 = empty */
} hent;

typedef size_t (*scan_fn)(const uint32_t *blk, uint32_t cap, uint32_t off, uint32_t n, const box *q,
                          uint32_t need, uint32_t *out);

struct registry {
    grid g[2]; /* [0] pilots, [1] controllers */
    slot_hot *hot;
    slot_cold *cold;
    uint32_t nslots, cap_slots, free_head;
    uint32_t stamp; /* visit de-duplication: one value per query */
    size_t count;
    hent *ht; /* callsign -> slot, open addressing, at most half full */
    uint32_t ht_mask;
    uint32_t seed; /* per-process hash key: callsigns can't be picked to collide */
    scan_fn scan;
    const char *kernel;
};

/* ---- coordinates ---------------------------------------------------------- */

static uint32_t bam_lat(double lat)
{
    if (!(lat >= -90.0))
        lat = lat < 0 ? -90.0 : 0.0; /* also NaN */
    if (lat > 90.0)
        lat = 90.0;
    return (uint32_t)((lat + 90.0) * BAM_PER_DEG + 0.5); /* 0 .. 2^31 */
}

static uint32_t bam_lon(double lon)
{
    if (!(lon >= -180.0 && lon <= 180.0)) {
        lon = fmod(lon, 360.0);
        if (!(lon >= -360.0 && lon <= 360.0))
            lon = 0.0;
    }
    /* -180 and 180 are the same meridian: both become 2^31. */
    return (uint32_t)(uint64_t)(int64_t)floor(lon * BAM_PER_DEG + 0.5);
}

static uint32_t bam_ext(double deg)
{
    double v;
    if (!(deg > 0.0))
        return 0;
    v = deg * BAM_PER_DEG + 0.5;
    return v >= (double)EXT_MAX ? EXT_MAX : (uint32_t)v;
}

/* The box of a centre: range north and south, and the same distance east
 * and west at the centre's latitude (everything, near a pole). */
static void make_box(double lat, double lon, double range_m, box *b)
{
    double dlat = range_m / M_PER_DEG_LAT, c = cos(lat * DEG2RAD), dlon;
    dlon = c > 1e-9 ? dlat / c : 360.0;
    if (!(dlon <= 180.0))
        dlon = 180.0;
    b->lat = bam_lat(lat);
    b->lon = bam_lon(lon);
    b->dlat = bam_ext(dlat);
    b->dlon = bam_ext(dlon);
}

static unsigned level_of(const box *b)
{
    uint32_t ext = b->dlat > b->dlon ? b->dlat : b->dlon;
    unsigned l = 0;
    while (l < NLEV - 1u && ((uint32_t)1 << (BASE_SHIFT + l)) < ext)
        l++;
    return l;
}

/* ---- the range test ---------------------------------------------------------
 *
 * Entry e is in range of box q when, on both axes,
 *     min(|e - q|, EXT_MAX) <= e.extent + q.extent
 * with |e - q| the shorter way round the circle. Every kernel below computes
 * exactly this; they differ only in how many entries they test at once.
 * Each writes the owners of the entries in range, among n starting at off,
 * that carry every flag in `need`, and returns how many it wrote. A kernel
 * may read past n up to the next multiple of 8 (cell capacities are
 * multiples of 8). */

static unsigned ctz32(uint32_t v)
{
#if defined(__GNUC__) || defined(__clang__)
    return (unsigned)__builtin_ctz(v);
#else
    unsigned n = 0;
    while (!(v & 1u)) {
        v >>= 1;
        n++;
    }
    return n;
#endif
}

static unsigned ctz64(uint64_t v)
{
#if defined(__GNUC__) || defined(__clang__)
    return (unsigned)__builtin_ctzll(v);
#else
    uint32_t lo = (uint32_t)v;
    return lo ? ctz32(lo) : 32u + ctz32((uint32_t)(v >> 32));
#endif
}

static uint32_t ring_dist(uint32_t a, uint32_t b)
{
    uint32_t d = a - b, e = b - a;
    if (e < d)
        d = e;
    return d > EXT_MAX ? EXT_MAX : d;
}

static size_t scan_scalar(const uint32_t *blk, uint32_t cap, uint32_t off, uint32_t n, const box *q,
                          uint32_t need, uint32_t *out)
{
    const uint32_t *lat = blk + off, *lon = lat + cap, *dlat = lon + cap, *dlon = dlat + cap, *ref = dlon + cap;
    size_t k = 0;
    uint32_t i;
    for (i = 0; i < n; i++) {
        if (ring_dist(lat[i], q->lat) <= dlat[i] + q->dlat && ring_dist(lon[i], q->lon) <= dlon[i] + q->dlon &&
            (ref[i] & need) == need)
            out[k++] = ref[i];
    }
    return k;
}

#ifdef HAVE_NEON
static size_t scan_neon(const uint32_t *blk, uint32_t cap, uint32_t off, uint32_t n, const box *q,
                        uint32_t need, uint32_t *out)
{
    static const uint32_t lane_bits[4] = {1u, 2u, 4u, 8u};
    const uint32_t *lat = blk + off, *lon = lat + cap, *dlat = lon + cap, *dlon = dlat + cap, *ref = dlon + cap;
    const uint32x4_t qlat = vdupq_n_u32(q->lat), qlon = vdupq_n_u32(q->lon);
    const uint32x4_t qdlat = vdupq_n_u32(q->dlat), qdlon = vdupq_n_u32(q->dlon);
    const uint32x4_t lim = vdupq_n_u32(EXT_MAX), needv = vdupq_n_u32(need), zero = vdupq_n_u32(0);
    const uint32x4_t bits = vld1q_u32(lane_bits);
    size_t k = 0;
    uint32_t i;
    for (i = 0; i < n; i += 4) {
        uint32x4_t d, dy, dx, m, r;
        uint32_t mask;
        d = vsubq_u32(vld1q_u32(lat + i), qlat);
        dy = vminq_u32(vminq_u32(d, vsubq_u32(zero, d)), lim);
        d = vsubq_u32(vld1q_u32(lon + i), qlon);
        dx = vminq_u32(vminq_u32(d, vsubq_u32(zero, d)), lim);
        r = vld1q_u32(ref + i);
        m = vandq_u32(vcleq_u32(dy, vaddq_u32(vld1q_u32(dlat + i), qdlat)),
                      vcleq_u32(dx, vaddq_u32(vld1q_u32(dlon + i), qdlon)));
        m = vandq_u32(m, vceqq_u32(vandq_u32(r, needv), needv));
        mask = vaddvq_u32(vandq_u32(m, bits));
        if (n - i < 4)
            mask &= (1u << (n - i)) - 1u;
        while (mask) {
            out[k++] = ref[i + ctz32(mask)];
            mask &= mask - 1u;
        }
    }
    return k;
}
#endif

#ifdef HAVE_SSE2
/* SSE2 has no unsigned 32-bit compare or minimum, so distances are taken as
 * signed absolute values (with the one overflowing value, half a turn,
 * stepped down to EXT_MAX) and compared against sums that may have the top
 * bit set. */
static __m128i sse2_ring_dist(__m128i a, __m128i b)
{
    __m128i d = _mm_sub_epi32(a, b), s = _mm_srai_epi32(d, 31);
    d = _mm_sub_epi32(_mm_xor_si128(d, s), s);
    return _mm_add_epi32(d, _mm_srai_epi32(d, 31));
}

/* dist <= sum, where 0 <= dist <= EXT_MAX and sum is unsigned. */
static __m128i sse2_within(__m128i dist, __m128i sum)
{
    return _mm_or_si128(_mm_srai_epi32(sum, 31), _mm_andnot_si128(_mm_cmpgt_epi32(dist, sum), _mm_set1_epi32(-1)));
}

static size_t scan_sse2(const uint32_t *blk, uint32_t cap, uint32_t off, uint32_t n, const box *q,
                        uint32_t need, uint32_t *out)
{
    const uint32_t *lat = blk + off, *lon = lat + cap, *dlat = lon + cap, *dlon = dlat + cap, *ref = dlon + cap;
    const __m128i qlat = _mm_set1_epi32((int)q->lat), qlon = _mm_set1_epi32((int)q->lon);
    const __m128i qdlat = _mm_set1_epi32((int)q->dlat), qdlon = _mm_set1_epi32((int)q->dlon);
    const __m128i needv = _mm_set1_epi32((int)need);
    size_t k = 0;
    uint32_t i;
    for (i = 0; i < n; i += 4) {
        __m128i dy = sse2_ring_dist(_mm_loadu_si128((const __m128i *)(const void *)(lat + i)), qlat);
        __m128i dx = sse2_ring_dist(_mm_loadu_si128((const __m128i *)(const void *)(lon + i)), qlon);
        __m128i sy = _mm_add_epi32(_mm_loadu_si128((const __m128i *)(const void *)(dlat + i)), qdlat);
        __m128i sx = _mm_add_epi32(_mm_loadu_si128((const __m128i *)(const void *)(dlon + i)), qdlon);
        __m128i r = _mm_loadu_si128((const __m128i *)(const void *)(ref + i));
        __m128i m = _mm_and_si128(sse2_within(dy, sy), sse2_within(dx, sx));
        uint32_t mask;
        m = _mm_and_si128(m, _mm_cmpeq_epi32(_mm_and_si128(r, needv), needv));
        mask = (uint32_t)_mm_movemask_ps(_mm_castsi128_ps(m));
        if (n - i < 4)
            mask &= (1u << (n - i)) - 1u;
        while (mask) {
            out[k++] = ref[i + ctz32(mask)];
            mask &= mask - 1u;
        }
    }
    return k;
}
#endif

#ifdef HAVE_AVX2
__attribute__((target("avx2"))) static size_t scan_avx2(const uint32_t *blk, uint32_t cap, uint32_t off,
                                                        uint32_t n, const box *q, uint32_t need, uint32_t *out)
{
    const uint32_t *lat = blk + off, *lon = lat + cap, *dlat = lon + cap, *dlon = dlat + cap, *ref = dlon + cap;
    const __m256i qlat = _mm256_set1_epi32((int)q->lat), qlon = _mm256_set1_epi32((int)q->lon);
    const __m256i qdlat = _mm256_set1_epi32((int)q->dlat), qdlon = _mm256_set1_epi32((int)q->dlon);
    const __m256i lim = _mm256_set1_epi32((int)EXT_MAX), needv = _mm256_set1_epi32((int)need);
    const __m256i zero = _mm256_setzero_si256();
    size_t k = 0;
    uint32_t i;
    for (i = 0; i < n; i += 8) {
        __m256i d, dy, dx, sy, sx, r, m;
        uint32_t mask;
        d = _mm256_sub_epi32(_mm256_loadu_si256((const __m256i *)(const void *)(lat + i)), qlat);
        dy = _mm256_min_epu32(_mm256_min_epu32(d, _mm256_sub_epi32(zero, d)), lim);
        d = _mm256_sub_epi32(_mm256_loadu_si256((const __m256i *)(const void *)(lon + i)), qlon);
        dx = _mm256_min_epu32(_mm256_min_epu32(d, _mm256_sub_epi32(zero, d)), lim);
        sy = _mm256_add_epi32(_mm256_loadu_si256((const __m256i *)(const void *)(dlat + i)), qdlat);
        sx = _mm256_add_epi32(_mm256_loadu_si256((const __m256i *)(const void *)(dlon + i)), qdlon);
        r = _mm256_loadu_si256((const __m256i *)(const void *)(ref + i));
        /* a <= b, unsigned, is max(a, b) == b */
        m = _mm256_and_si256(_mm256_cmpeq_epi32(_mm256_max_epu32(dy, sy), sy),
                             _mm256_cmpeq_epi32(_mm256_max_epu32(dx, sx), sx));
        m = _mm256_and_si256(m, _mm256_cmpeq_epi32(_mm256_and_si256(r, needv), needv));
        mask = (uint32_t)_mm256_movemask_ps(_mm256_castsi256_ps(m));
        if (n - i < 8)
            mask &= (1u << (n - i)) - 1u;
        while (mask) {
            out[k++] = ref[i + ctz32(mask)];
            mask &= mask - 1u;
        }
    }
    return k;
}
#endif

#ifdef HAVE_AVX2
static int cpu_has_avx2(void)
{
#ifdef OPENFSD_ASSUME_AVX2 /* for tests under an emulator that runs AVX2 but does not advertise it */
    return 1;
#else
    return __builtin_cpu_supports("avx2") != 0;
#endif
}
#endif

int registry_set_kernel(registry *r, const char *name)
{
    if (strcmp(name, "scalar") == 0) {
        r->scan = scan_scalar;
        r->kernel = "scalar";
        return 0;
    }
#ifdef HAVE_NEON
    if (strcmp(name, "neon") == 0) {
        r->scan = scan_neon;
        r->kernel = "neon";
        return 0;
    }
#endif
#ifdef HAVE_SSE2
    if (strcmp(name, "sse2") == 0) {
        r->scan = scan_sse2;
        r->kernel = "sse2";
        return 0;
    }
#endif
#ifdef HAVE_AVX2
    if (strcmp(name, "avx2") == 0 && cpu_has_avx2()) {
        r->scan = scan_avx2;
        r->kernel = "avx2";
        return 0;
    }
#endif
    return -1;
}

const char *registry_kernel(const registry *r) { return r->kernel; }

/* ---- lifecycle ------------------------------------------------------------ */

registry *registry_new(void)
{
    registry *r = calloc(1, sizeof *r);
    unsigned char k[4];
    unsigned gi, l;
    if (r == NULL)
        return NULL;
    r->ht_mask = 1023u;
    r->ht = calloc((size_t)r->ht_mask + 1u, sizeof *r->ht);
    if (r->ht == NULL) {
        free(r);
        return NULL;
    }
    r->free_head = NO_SLOT;
    if (crypto_random(k, sizeof k) == 0)
        r->seed = (uint32_t)k[0] | (uint32_t)k[1] << 8 | (uint32_t)k[2] << 16 | (uint32_t)k[3] << 24;
    for (gi = 0; gi < 2; gi++) {
        for (l = 0; l < NLEV; l++) {
            level *lv = &r->g[gi].lv[l];
            lv->shift = BASE_SHIFT + l;
            lv->nx = 1u << (32u - lv->shift);
            lv->ny = lv->nx > 1u ? lv->nx / 2u : 1u;
            lv->wpr = (lv->nx + 63u) / 64u;
        }
    }
    if (registry_set_kernel(r, "avx2") != 0 && registry_set_kernel(r, "neon") != 0 &&
        registry_set_kernel(r, "sse2") != 0)
        (void)registry_set_kernel(r, "scalar");
    return r;
}

void registry_free(registry *r)
{
    unsigned gi, l;
    size_t i;
    if (r == NULL)
        return;
    for (gi = 0; gi < 2; gi++) {
        for (l = 0; l < NLEV; l++) {
            level *lv = &r->g[gi].lv[l];
            if (lv->cells != NULL)
                for (i = 0; i < (size_t)lv->nx * lv->ny; i++)
                    free(lv->cells[i].v);
            free(lv->cells);
            free(lv->occ);
        }
    }
    free(r->hot);
    free(r->cold);
    free(r->ht);
    free(r);
}

size_t registry_count(const registry *r) { return r->count; }

size_t registry_bytes(const registry *r)
{
    size_t total = sizeof *r + ((size_t)r->ht_mask + 1u) * sizeof *r->ht +
                   (size_t)r->cap_slots * (sizeof *r->hot + sizeof *r->cold);
    unsigned gi, l;
    size_t i;
    for (gi = 0; gi < 2; gi++) {
        for (l = 0; l < NLEV; l++) {
            const level *lv = &r->g[gi].lv[l];
            if (lv->cells == NULL)
                continue;
            total += (size_t)lv->nx * lv->ny * sizeof *lv->cells + (size_t)lv->ny * lv->wpr * sizeof *lv->occ;
            for (i = 0; i < (size_t)lv->nx * lv->ny; i++)
                total += (size_t)lv->cells[i].cap * NFIELDS * sizeof(uint32_t);
        }
    }
    return total;
}

/* ---- callsign table ------------------------------------------------------- */

static uint32_t hash_cs(const registry *r, slice cs)
{
    uint32_t h = 2166136261u ^ r->seed;
    size_t i;
    for (i = 0; i < cs.n; i++)
        h = (h ^ (unsigned char)cs.p[i]) * 16777619u;
    h ^= h >> 16; /* FNV's low bits depend only on low bits: mix the high ones in */
    h *= 0x7feb352du;
    h ^= h >> 15;
    return h;
}

static uint32_t find_slot(const registry *r, slice cs, uint32_t h)
{
    uint32_t i;
    for (i = h & r->ht_mask; r->ht[i].slot1 != 0; i = (i + 1u) & r->ht_mask) {
        if (r->ht[i].hash == h) {
            const session *s = r->hot[r->ht[i].slot1 - 1u].s;
            if (s->callsign_len == cs.n && memcmp(s->callsign, cs.p, cs.n) == 0)
                return r->ht[i].slot1 - 1u;
        }
    }
    return NO_SLOT;
}

session *registry_find(registry *r, slice cs)
{
    uint32_t slot = find_slot(r, cs, hash_cs(r, cs));
    return slot == NO_SLOT ? NULL : r->hot[slot].s;
}

static void ht_put(hent *ht, uint32_t mask, uint32_t h, uint32_t slot)
{
    uint32_t i = h & mask;
    while (ht[i].slot1 != 0)
        i = (i + 1u) & mask;
    ht[i].hash = h;
    ht[i].slot1 = slot + 1u;
}

/* Room for one more callsign at no more than half full. */
static int ht_reserve(registry *r)
{
    uint32_t size = r->ht_mask + 1u, i;
    hent *nt;
    if ((r->count + 1u) * 2u <= size)
        return 0;
    if (size > 0x40000000u)
        return -1;
    nt = calloc((size_t)size * 2u, sizeof *nt);
    if (nt == NULL)
        return -1;
    for (i = 0; i < size; i++)
        if (r->ht[i].slot1 != 0)
            ht_put(nt, size * 2u - 1u, r->ht[i].hash, r->ht[i].slot1 - 1u);
    free(r->ht);
    r->ht = nt;
    r->ht_mask = size * 2u - 1u;
    return 0;
}

/* Linear probing without tombstones: close the gap by moving back every
 * later entry of the run that may live at or before it. */
static void ht_del(registry *r, uint32_t slot, uint32_t h)
{
    uint32_t mask = r->ht_mask, i = h & mask, j;
    while (r->ht[i].slot1 != slot + 1u) {
        if (r->ht[i].slot1 == 0)
            return;
        i = (i + 1u) & mask;
    }
    for (j = (i + 1u) & mask; r->ht[j].slot1 != 0; j = (j + 1u) & mask) {
        uint32_t home = r->ht[j].hash & mask;
        if (((j - home) & mask) >= ((j - i) & mask)) {
            r->ht[i] = r->ht[j];
            i = j;
        }
    }
    r->ht[i].slot1 = 0;
}

/* ---- cells ------------------------------------------------------------------ */

static int level_alloc(level *lv)
{
    if (lv->cells != NULL)
        return 0;
    lv->cells = calloc((size_t)lv->nx * lv->ny, sizeof *lv->cells);
    lv->occ = calloc((size_t)lv->ny * lv->wpr, sizeof *lv->occ);
    if (lv->cells == NULL || lv->occ == NULL) {
        free(lv->cells);
        free(lv->occ);
        lv->cells = NULL;
        lv->occ = NULL;
        return -1;
    }
    return 0;
}

static uint32_t cell_of(const level *lv, const box *b)
{
    uint32_t x = b->lon >> lv->shift, y = b->lat >> lv->shift;
    if (y >= lv->ny)
        y = lv->ny - 1u; /* the north pole itself */
    return y * lv->nx + x;
}

static int cell_resize(cell *c, uint32_t ncap)
{
    uint32_t *nv = calloc((size_t)ncap * NFIELDS, sizeof *nv);
    unsigned f;
    if (nv == NULL)
        return -1;
    for (f = 0; f < NFIELDS; f++)
        if (c->n)
            memcpy(nv + (size_t)f * ncap, c->v + (size_t)f * c->cap, (size_t)c->n * sizeof *nv);
    free(c->v);
    c->v = nv;
    c->cap = ncap;
    return 0;
}

static void cell_store(cell *c, uint32_t pos, const box *b, uint32_t ref)
{
    uint32_t *v = c->v + pos;
    v[(size_t)F_LAT * c->cap] = b->lat;
    v[(size_t)F_LON * c->cap] = b->lon;
    v[(size_t)F_DLAT * c->cap] = b->dlat;
    v[(size_t)F_DLON * c->cap] = b->dlon;
    v[(size_t)F_REF * c->cap] = ref;
}

static void cell_load(const cell *c, uint32_t pos, box *b)
{
    const uint32_t *v = c->v + pos;
    b->lat = v[(size_t)F_LAT * c->cap];
    b->lon = v[(size_t)F_LON * c->cap];
    b->dlat = v[(size_t)F_DLAT * c->cap];
    b->dlon = v[(size_t)F_DLON * c->cap];
}

static void level_widen(level *lv, const box *b)
{
    if (b->dlat > lv->max_dlat)
        lv->max_dlat = b->dlat;
    if (b->dlon > lv->max_dlon)
        lv->max_dlon = b->dlon;
}

/* Take the entry at lc out of its cell: the cell's last entry fills the gap. */
static void entry_remove(registry *r, grid *g, const loc *lc)
{
    level *lv = &g->lv[lc->level];
    cell *c = &lv->cells[lc->cell];
    uint32_t last = c->n - 1u, ref = c->v[(size_t)F_REF * c->cap + lc->pos];
    unsigned f;
    if (lc->pos != last) {
        uint32_t moved;
        for (f = 0; f < NFIELDS; f++)
            c->v[(size_t)f * c->cap + lc->pos] = c->v[(size_t)f * c->cap + last];
        moved = c->v[(size_t)F_REF * c->cap + lc->pos];
        r->cold[REF_SLOT(moved)].c[REF_CENTRE(moved)].pos = lc->pos;
    }
    c->n = last;
    lv->n--;
    if (ref & REG_VELOCITY)
        lv->nvel--;
    if (lv->n == 0)
        lv->max_dlat = lv->max_dlon = 0;
    if (c->n == 0) {
        uint32_t x = lc->cell % lv->nx, y = lc->cell / lv->nx;
        lv->occ[(size_t)y * lv->wpr + (x >> 6)] &= ~((uint64_t)1 << (x & 63u));
        free(c->v);
        c->v = NULL;
        c->cap = 0;
    } else if (c->cap > MIN_CELL_CAP && c->n <= c->cap / 4u) {
        (void)cell_resize(c, c->cap / 2u); /* best effort */
    }
}

/* File (or refile) centre `ci` of `slot` as box b. On failure nothing has
 * changed. */
static int entry_place(registry *r, grid *g, uint32_t slot, unsigned ci, const box *b)
{
    loc *lc = &r->cold[slot].c[ci];
    uint32_t ref = slot << 8 | (uint32_t)ci << 4 | r->hot[slot].flags;
    unsigned l = level_of(b);
    level *lv = &g->lv[l];
    uint32_t ci_new;
    cell *c;
    if (level_alloc(lv) != 0)
        return -1;
    ci_new = cell_of(lv, b);
    c = &lv->cells[ci_new];
    if (lc->used && lc->level == l && lc->cell == ci_new) {
        cell_store(c, lc->pos, b, ref);
        level_widen(lv, b);
        return 0;
    }
    if (c->n == c->cap && cell_resize(c, c->cap ? c->cap * 2u : MIN_CELL_CAP) != 0)
        return -1;
    if (lc->used)
        entry_remove(r, g, lc);
    if (c->n == 0) {
        uint32_t x = ci_new % lv->nx, y = ci_new / lv->nx;
        lv->occ[(size_t)y * lv->wpr + (x >> 6)] |= (uint64_t)1 << (x & 63u);
    }
    cell_store(c, c->n, b, ref);
    lc->level = (unsigned char)l;
    lc->cell = ci_new;
    lc->pos = c->n;
    lc->used = 1;
    c->n++;
    lv->n++;
    if (ref & REG_VELOCITY)
        lv->nvel++;
    level_widen(lv, b);
    return 0;
}

/* ---- membership ------------------------------------------------------------- */

static uint32_t slot_take(registry *r)
{
    uint32_t slot;
    if (r->free_head != NO_SLOT) {
        slot = r->free_head;
        r->free_head = r->cold[slot].next_free;
        return slot;
    }
    if (r->nslots == r->cap_slots) {
        uint32_t ncap = r->cap_slots ? r->cap_slots * 2u : 256u;
        slot_hot *nh;
        slot_cold *nc;
        if (r->cap_slots >= MAX_SLOTS / 2u)
            return NO_SLOT;
        nh = realloc(r->hot, (size_t)ncap * sizeof *nh);
        if (nh == NULL)
            return NO_SLOT;
        r->hot = nh;
        nc = realloc(r->cold, (size_t)ncap * sizeof *nc);
        if (nc == NULL)
            return NO_SLOT;
        r->cold = nc;
        r->cap_slots = ncap;
    }
    return r->nslots++;
}

static void slot_release(registry *r, uint32_t slot)
{
    r->hot[slot].s = NULL;
    r->hot[slot].flags = 0;
    r->cold[slot].next_free = r->free_head;
    r->free_head = slot;
}

int registry_add(registry *r, session *s)
{
    slice cs = slice_make(s->callsign, s->callsign_len);
    uint32_t h = hash_cs(r, cs), slot;
    grid *g = &r->g[s->is_atc ? 1 : 0];
    box b;
    int i;
    if (find_slot(r, cs, h) != NO_SLOT)
        return REG_ERR_IN_USE;
    if (ht_reserve(r) != 0)
        return REG_ERR_NOMEM;
    slot = slot_take(r);
    if (slot == NO_SLOT)
        return REG_ERR_NOMEM;
    r->hot[slot].s = s;
    r->hot[slot].stamp = 0;
    r->hot[slot].flags = (s->is_atc ? REG_ATC : 0u) |
                         (s->proto_rev >= FSD_PROTO_REV_VATSIM2022 ? REG_VELOCITY : 0u) |
                         (s->rating >= FSD_RATING_SUPERVISOR ? REG_SUPERVISOR : 0u) |
                         (s->is_peer ? 0u : REG_REAL);
    memset(&r->cold[slot], 0, sizeof r->cold[slot]);
    r->hot[slot].plat = bam_lat(s->lat);
    r->hot[slot].plon = bam_lon(s->lon);
    r->hot[slot].palt_ft = s->altitude;
    /* A client that has not reported a position yet sits where its fields
     * say (0, 0 after login), as it always has. */
    make_box(s->lat, s->lon, s->range_m, &b);
    if (entry_place(r, g, slot, 0, &b) != 0) {
        slot_release(r, slot);
        return REG_ERR_NOMEM;
    }
    for (i = 0; i < FSD_MAX_SEC_CENTERS; i++) {
        if (!s->sec_valid[i])
            continue;
        make_box(s->sec_lat[i], s->sec_lon[i], s->range_m, &b);
        if (entry_place(r, g, slot, (unsigned)i + 1u, &b) != 0) {
            int k;
            for (k = 0; k <= i; k++)
                if (r->cold[slot].c[k].used)
                    entry_remove(r, g, &r->cold[slot].c[k]);
            slot_release(r, slot);
            return REG_ERR_NOMEM;
        }
    }
    ht_put(r->ht, r->ht_mask, h, slot);
    s->reg_slot = slot;
    s->registered = 1;
    r->count++;
    return 0;
}

void registry_remove(registry *r, session *s)
{
    grid *g = &r->g[s->is_atc ? 1 : 0];
    uint32_t slot = s->reg_slot;
    unsigned i;
    if (!s->registered)
        return;
    for (i = 0; i < NCENT; i++)
        if (r->cold[slot].c[i].used)
            entry_remove(r, g, &r->cold[slot].c[i]);
    ht_del(r, slot, hash_cs(r, slice_make(s->callsign, s->callsign_len)));
    slot_release(r, slot);
    s->registered = 0;
    r->count--;
}

int registry_update_position(registry *r, session *s, double lat, double lon, double range_m)
{
    if (s->registered) {
        grid *g = &r->g[s->is_atc ? 1 : 0];
        int range_changed = range_m != s->range_m, i;
        box b;
        make_box(lat, lon, range_m, &b);
        if (entry_place(r, g, s->reg_slot, 0, &b) != 0)
            return REG_ERR_NOMEM;
        /* Secondary centres share the range. */
        for (i = 0; range_changed && i < FSD_MAX_SEC_CENTERS; i++) {
            if (!s->sec_valid[i])
                continue;
            make_box(s->sec_lat[i], s->sec_lon[i], range_m, &b);
            if (entry_place(r, g, s->reg_slot, (unsigned)i + 1u, &b) != 0)
                return REG_ERR_NOMEM;
        }
    }
    s->lat = lat;
    s->lon = lon;
    s->range_m = range_m;
    return 0;
}

void registry_set_point(registry *r, session *s, double lat, double lon, double alt_ft)
{
    slot_hot *h;
    if (!s->registered)
        return;
    h = &r->hot[s->reg_slot];
    h->plat = bam_lat(lat);
    h->plon = bam_lon(lon);
    if (!(alt_ft >= -100000.0 && alt_ft <= 1000000.0))
        alt_ft = 0.0; /* also NaN */
    h->palt_ft = (int32_t)alt_ft;
}

int registry_set_secondary(registry *r, session *s, int idx, double lat, double lon)
{
    if (idx < 0 || idx >= FSD_MAX_SEC_CENTERS)
        return 0;
    if (s->registered) {
        box b;
        make_box(lat, lon, s->range_m, &b);
        if (entry_place(r, &r->g[s->is_atc ? 1 : 0], s->reg_slot, (unsigned)idx + 1u, &b) != 0)
            return REG_ERR_NOMEM;
    }
    s->sec_valid[idx] = 1;
    s->sec_lat[idx] = lat;
    s->sec_lon[idx] = lon;
    return 0;
}

/* ---- queries ------------------------------------------------------------------ */

typedef struct {
    registry *r;
    box q;
    uint32_t need;
    uint32_t cur; /* this query's stamp */
    session *from;
    visit_fn fn;
    void *ctx;
    /* Tiers (registry_each_in_range_tiers), else tq is NULL. */
    tier_query *tq;
    uint32_t tlat, tlon;          /* the sender's point */
    double talt_m;
    double m_per_bam_lon;         /* metres per binary angle of longitude at the sender */
    double max_m2[FSD_MAX_TIERS]; /* squared outer distance of each tier but the last */
} query;

#define M_PER_BAM (2.0 * PI * EARTH_RADIUS_M / 4294967296.0)
#define M_PER_FT 0.3048

/* Drop the pilots among hits whose tier does not get this line; keep the
 * rest in order. Reads only the hot slots the delivery loop reads anyway. */
static size_t tier_filter(const query *qy, uint32_t *hits, size_t k)
{
    const slot_hot *hot = qy->r->hot;
    tier_query *tq = qy->tq;
    size_t i, m = 0, last = tq->n - 1u;
    for (i = 0; i < k; i++) {
        const slot_hot *h = &hot[REF_SLOT(hits[i])];
        /* The sender and anyone already visited are skipped later anyway. */
        if (!(h->flags & REG_ATC) && h->stamp != qy->cur) {
            /* Equirectangular at the sender: within 50 nm it is far closer
             * than the tier bounds need. */
            double dy = (double)(int32_t)(h->plat - qy->tlat) * M_PER_BAM;
            double dx = (double)(int32_t)(h->plon - qy->tlon) * qy->m_per_bam_lon;
            double dz = (double)h->palt_ft * M_PER_FT - qy->talt_m;
            double d2 = dx * dx + dy * dy + dz * dz;
            size_t t = 0;
            while (t < last && d2 > qy->max_m2[t])
                t++;
            if (!((tq->mask >> t) & 1u)) {
                tq->dropped++;
                continue;
            }
        }
        hits[m++] = hits[i];
    }
    return m;
}

static void prefetch(const void *p)
{
#if defined(__GNUC__) || defined(__clang__)
    __builtin_prefetch(p, 1, 3);
#else
    (void)p;
#endif
}

#define PF_FAR 8u  /* hits ahead to load the session */
#define PF_NEAR 4u /* hits ahead to load the end of its output queue */

static void scan_cell(const query *qy, const cell *c)
{
    registry *r = qy->r;
    slot_hot *hot = r->hot;
    uint32_t hits[SCAN_CHUNK], off;
    for (off = 0; off < c->n; off += SCAN_CHUNK) {
        uint32_t n = c->n - off < SCAN_CHUNK ? c->n - off : SCAN_CHUNK;
        size_t k = r->scan(c->v, c->cap, off, n, &qy->q, qy->need, hits), i;
        if (qy->tq != NULL)
            k = tier_filter(qy, hits, k);
        for (i = 0; i < k; i++) {
            slot_hot *h = &hot[REF_SLOT(hits[i])];
            /* The visitor appends to the session's output queue: load the
             * session eight hits ahead, and four ahead (by then the session
             * has arrived) the end of its queue. Each is a cache miss
             * otherwise, and in busy airspace they are most of the cost. */
            if (i + PF_FAR < k)
                prefetch(hot[REF_SLOT(hits[i + PF_FAR])].s);
            if (i + PF_NEAR < k) {
                const session *t = hot[REF_SLOT(hits[i + PF_NEAR])].s;
                if (t->out.p != NULL) {
                    prefetch(t->out.p + t->out.len);
                    prefetch(t->out.p + t->out.len + 64);
                }
            }
            if (h->stamp == qy->cur)
                continue; /* the sender, or already reached through another centre */
            h->stamp = qy->cur;
            qy->fn(qy->from, h->s, qy->ctx);
        }
    }
}

/* Occupied cells of one row among columns a..b (a <= b). */
static void scan_span(const query *qy, const level *lv, uint32_t y, uint32_t a, uint32_t b)
{
    const uint64_t *row = lv->occ + (size_t)y * lv->wpr;
    const cell *cells = lv->cells + (size_t)y * lv->nx;
    uint32_t w, w0 = a >> 6, w1 = b >> 6;
    for (w = w0; w <= w1; w++) {
        uint64_t bits = row[w];
        if (w == w0)
            bits &= ~(uint64_t)0 << (a & 63u);
        if (w == w1)
            bits &= ~(uint64_t)0 >> (63u - (b & 63u));
        while (bits) {
            scan_cell(qy, &cells[(w << 6) + ctz64(bits)]);
            bits &= bits - 1u;
        }
    }
}

static void grid_query(const query *qy, const grid *g)
{
    const box *q = &qy->q;
    unsigned l;
    for (l = 0; l < NLEV; l++) {
        const level *lv = &g->lv[l];
        uint64_t wy, wx, ylo, yhi;
        uint32_t y, y0, y1, x0, ncols;
        if (lv->n == 0 || ((qy->need & REG_VELOCITY) && lv->nvel == 0))
            continue;
        /* A centre filed here can be in range only within the query's own
         * extent plus the largest extent filed here. */
        wy = (uint64_t)q->dlat + lv->max_dlat;
        ylo = q->lat > wy ? q->lat - wy : 0;
        yhi = q->lat + wy;
        y0 = (uint32_t)(ylo >> lv->shift);
        y1 = yhi >> lv->shift >= lv->ny ? lv->ny - 1u : (uint32_t)(yhi >> lv->shift);
        if (y0 > y1)
            y0 = y1;
        wx = (uint64_t)q->dlon + lv->max_dlon;
        if (2u * wx + ((uint64_t)1 << lv->shift) >= ((uint64_t)1 << 32)) {
            x0 = 0;
            ncols = lv->nx;
        } else {
            uint32_t x1 = (q->lon + (uint32_t)wx) >> lv->shift;
            x0 = (q->lon - (uint32_t)wx) >> lv->shift;
            ncols = ((x1 - x0) & (lv->nx - 1u)) + 1u;
        }
        for (y = y0; y <= y1; y++) {
            if (x0 + ncols <= lv->nx) {
                scan_span(qy, lv, y, x0, x0 + ncols - 1u);
            } else { /* across the antimeridian */
                scan_span(qy, lv, y, x0, lv->nx - 1u);
                scan_span(qy, lv, y, 0, x0 + ncols - 1u - lv->nx);
            }
        }
    }
}

static uint32_t next_stamp(registry *r)
{
    if (++r->stamp == 0) {
        uint32_t i;
        for (i = 0; i < r->nslots; i++)
            r->hot[i].stamp = 0;
        r->stamp = 1;
    }
    return r->stamp;
}

static void each_in_range(registry *r, session *from, unsigned need, query *qy, visit_fn fn, void *ctx)
{
    box centres[NCENT];
    const slot_cold *sc;
    const grid *own;
    unsigned n = 0, i, gi;
    if (!from->registered)
        return;
    own = &r->g[from->is_atc ? 1 : 0];
    sc = &r->cold[from->reg_slot];
    for (i = 0; i < NCENT; i++)
        if (sc->c[i].used)
            cell_load(&own->lv[sc->c[i].level].cells[sc->c[i].cell], sc->c[i].pos, &centres[n++]);
    qy->r = r;
    qy->need = need & REF_FLAGS;
    qy->cur = next_stamp(r);
    qy->from = from;
    qy->fn = fn;
    qy->ctx = ctx;
    r->hot[from->reg_slot].stamp = qy->cur; /* never visit the sender */
    for (gi = (need & REG_ATC) ? 1u : 0u; gi < 2; gi++) {
        for (i = 0; i < n; i++) {
            qy->q = centres[i];
            grid_query(qy, &r->g[gi]);
        }
    }
}

void registry_each_in_range(registry *r, session *from, unsigned need, visit_fn fn, void *ctx)
{
    query qy;
    qy.tq = NULL;
    each_in_range(r, from, need, &qy, fn, ctx);
}

void registry_each_in_range_tiers(registry *r, session *from, unsigned need, tier_query *tq, visit_fn fn,
                                  void *ctx)
{
    query qy;
    size_t k;
    qy.tq = NULL;
    /* A line every tier gets needs no distances. */
    if (tq->n > 0 && tq->n <= FSD_MAX_TIERS && tq->mask != (1u << tq->n) - 1u) {
        double c = cos(tq->lat * DEG2RAD);
        qy.tq = tq;
        qy.tlat = bam_lat(tq->lat);
        qy.tlon = bam_lon(tq->lon);
        qy.talt_m = (tq->alt_ft >= -100000.0 && tq->alt_ft <= 1000000.0) ? tq->alt_ft * M_PER_FT : 0.0;
        qy.m_per_bam_lon = M_PER_BAM * (c > 0.0 ? c : 0.0);
        for (k = 0; k + 1u < tq->n; k++) {
            double m = tq->tiers[k].max_nm * METERS_PER_NM;
            qy.max_m2[k] = m * m;
        }
    }
    each_in_range(r, from, need, &qy, fn, ctx);
}

void registry_each(registry *r, session *from, unsigned need, visit_fn fn, void *ctx)
{
    uint32_t i;
    for (i = 0; i < r->nslots; i++) {
        session *s = r->hot[i].s;
        if (s != NULL && s != from && (r->hot[i].flags & need) == need)
            fn(from, s, ctx);
    }
}

/* ---- self-check (tests) ------------------------------------------------------- */

int registry_check(const registry *r)
{
    size_t live = 0, entries = 0, filed = 0;
    unsigned gi, l, ci;
    uint32_t i, k;
    for (i = 0; i < r->nslots; i++) {
        const session *s = r->hot[i].s;
        if (s == NULL)
            continue;
        live++;
        if (!s->registered || s->reg_slot != i)
            return -1;
        if (find_slot(r, slice_make(s->callsign, s->callsign_len),
                      hash_cs(r, slice_make(s->callsign, s->callsign_len))) != i)
            return -2;
        if (!r->cold[i].c[0].used)
            return -3;
        for (ci = 0; ci < NCENT; ci++) {
            const loc *lc = &r->cold[i].c[ci];
            const cell *c;
            if (!lc->used)
                continue;
            entries++;
            c = &r->g[s->is_atc ? 1 : 0].lv[lc->level].cells[lc->cell];
            if (lc->pos >= c->n || c->v[(size_t)F_REF * c->cap + lc->pos] != (i << 8 | ci << 4 | r->hot[i].flags))
                return -4;
        }
    }
    if (live != r->count)
        return -5;
    for (gi = 0; gi < 2; gi++) {
        for (l = 0; l < NLEV; l++) {
            const level *lv = &r->g[gi].lv[l];
            uint32_t n = 0, nvel = 0;
            if (lv->cells == NULL) {
                if (lv->n != 0)
                    return -6;
                continue;
            }
            for (i = 0; i < lv->nx * lv->ny; i++) {
                const cell *c = &lv->cells[i];
                int bit = (int)(lv->occ[(size_t)(i / lv->nx) * lv->wpr + ((i % lv->nx) >> 6)] >> ((i % lv->nx) & 63u) & 1u);
                if (bit != (c->n != 0) || c->n > c->cap || (c->cap % MIN_CELL_CAP) != 0 || (c->cap != 0) != (c->v != NULL))
                    return -7;
                for (k = 0; k < c->n; k++) {
                    box b;
                    uint32_t ref = c->v[(size_t)F_REF * c->cap + k];
                    cell_load(c, k, &b);
                    if (level_of(&b) != l || cell_of(lv, &b) != i || b.dlat > lv->max_dlat || b.dlon > lv->max_dlon)
                        return -8;
                    if (REF_SLOT(ref) >= r->nslots || r->hot[REF_SLOT(ref)].s == NULL)
                        return -9;
                    if (ref & REG_VELOCITY)
                        nvel++;
                }
                n += c->n;
            }
            if (n != lv->n || nvel != lv->nvel)
                return -10;
            filed += n;
        }
    }
    return filed == entries ? 0 : -11;
}

/* ---- geometry ----------------------------------------------------------------- */

double geo_distance_m(double lat1, double lon1, double lat2, double lon2)
{
    double dlat = (lat2 - lat1) * DEG2RAD, dlon = (lon2 - lon1) * DEG2RAD;
    double a = sin(dlat / 2) * sin(dlat / 2) +
               cos(lat1 * DEG2RAD) * cos(lat2 * DEG2RAD) * sin(dlon / 2) * sin(dlon / 2);
    return EARTH_RADIUS_M * 2.0 * atan2(sqrt(a), sqrt(1.0 - a));
}

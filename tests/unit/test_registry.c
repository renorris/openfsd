/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The range index against a brute-force reference.
 *
 * Random and hand-picked worlds (poles, the antimeridian, zero and huge
 * ranges, secondary centres, crowded cells) are driven through moves,
 * range changes and removals. After each step every sampled sender's
 * in-range set must equal the reference's, for every audience and for
 * every range-test kernel this build has.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "fsd/internal.h"

#define PI 3.14159265358979323846
#define M_PER_DEG_LAT (PI * 6371000.0 / 180.0)
/* The index rounds positions and extents to 2^-32 of a turn. Pairs whose
 * boxes touch within this margin (in degrees) may fall either way. */
#define EDGE 1e-6

static uint64_t rng = 0x243f6a8885a308d3u;

static uint64_t rnd(void)
{
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    return rng * 0x2545f4914f6cdd1du;
}

static double uniform(void) { return (double)(rnd() >> 11) / 9007199254740992.0; }
static unsigned pick(unsigned n) { return (unsigned)(rnd() % n); }

/* ---- reference: main's rule, in floating point -------------------------- */

static double ref_dlat(double range_m) { return range_m / M_PER_DEG_LAT; }

static double ref_dlon(double lat, double range_m)
{
    double c = cos(lat * PI / 180.0);
    double d = c > 1e-9 ? range_m / (M_PER_DEG_LAT * c) : 360.0;
    return d > 180.0 ? 180.0 : d;
}

static double lon_gap(double a, double b)
{
    double d = fmod(fabs(a - b), 360.0);
    return d > 180.0 ? 360.0 - d : d;
}

/* 1 in range, 0 out of range, -1 too close to the edge to call. */
static int ref_pair(double alat, double alon, double ar, double blat, double blon, double br)
{
    double my = ref_dlat(ar) + ref_dlat(br) - fabs(alat - blat);
    double mx = ref_dlon(alat, ar) + ref_dlon(blat, br) - lon_gap(alon, blon);
    if (my < -EDGE || mx < -EDGE)
        return 0;
    if (my > EDGE && mx > EDGE)
        return 1;
    return -1;
}

static int centres(const session *s, double *lat, double *lon)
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

static int ref_in_range(const session *a, const session *b)
{
    double alat[1 + FSD_MAX_SEC_CENTERS], alon[1 + FSD_MAX_SEC_CENTERS];
    double blat[1 + FSD_MAX_SEC_CENTERS], blon[1 + FSD_MAX_SEC_CENTERS];
    int na = centres(a, alat, alon), nb = centres(b, blat, blon), i, j, edge = 0;
    for (i = 0; i < na; i++) {
        for (j = 0; j < nb; j++) {
            int r = ref_pair(alat[i], alon[i], a->range_m, blat[j], blon[j], b->range_m);
            if (r == 1)
                return 1;
            if (r < 0)
                edge = 1;
        }
    }
    return edge ? -1 : 0;
}

static int has_flags(const session *s, unsigned need)
{
    if ((need & REG_ATC) && !s->is_atc)
        return 0;
    if ((need & REG_VELOCITY) && s->proto_rev < FSD_PROTO_REV_VATSIM2022)
        return 0;
    if ((need & REG_SUPERVISOR) && s->rating < FSD_RATING_SUPERVISOR)
        return 0;
    return 1;
}

/* ---- a world of bare sessions --------------------------------------------- */

#define MAX_W 1500

typedef struct {
    registry *r;
    session *s[MAX_W];
    int n;
    unsigned char seen[MAX_W];
    int dup; /* a client visited twice in one query */
    int self; /* the sender visited */
} world;

static void world_init(world *w)
{
    memset(w, 0, sizeof *w);
    w->r = registry_new();
}

static session *world_add(world *w, int is_atc, int rev, int rating, double lat, double lon, double range_m)
{
    session *s = calloc(1, sizeof *s);
    int id = w->n;
    memcpy(s->callsign, is_atc ? "A" : "P", 1);
    s->callsign[1] = (char)('0' + id / 1000 % 10);
    s->callsign[2] = (char)('0' + id / 100 % 10);
    s->callsign[3] = (char)('0' + id / 10 % 10);
    s->callsign[4] = (char)('0' + id % 10);
    s->callsign_len = 5;
    s->is_atc = (unsigned char)is_atc;
    s->proto_rev = rev;
    s->rating = rating;
    s->state = SESS_ONLINE;
    s->range_m = range_m;
    s->cid = id; /* index into the world, for the visitor */
    T_EQ_INT(registry_add(w->r, s), 0);
    T_EQ_INT(registry_update_position(w->r, s, lat, lon, range_m), 0);
    w->s[w->n++] = s;
    return s;
}

static void world_free(world *w)
{
    int i;
    for (i = 0; i < w->n; i++) {
        if (w->s[i] != NULL)
            registry_remove(w->r, w->s[i]);
        free(w->s[i]);
    }
    T_EQ_INT(registry_count(w->r), 0);
    T_EQ_INT(registry_check(w->r), 0);
    registry_free(w->r);
}

static void mark(session *from, session *to, void *ctx)
{
    world *w = ctx;
    if (to == from)
        w->self = 1;
    if (w->seen[to->cid])
        w->dup = 1;
    w->seen[to->cid] = 1;
}

/* Compare one sender's in-range set with the reference. Returns mismatches. */
static int check_sender(world *w, session *from, unsigned need)
{
    int i, bad = 0;
    memset(w->seen, 0, sizeof w->seen);
    registry_each_in_range(w->r, from, need, mark, w);
    for (i = 0; i < w->n; i++) {
        const session *to = w->s[i];
        int want;
        if (to == NULL || to == from)
            continue;
        want = has_flags(to, need) ? ref_in_range(from, to) : 0;
        if (want >= 0 && want != w->seen[i])
            bad++;
    }
    return bad;
}

static const char *const KERNELS[] = {"scalar", "neon", "sse2", "avx2"};

/* Every live sender (or a sample), every audience, every kernel. */
static void check_world(world *w, int sample)
{
    static const unsigned needs[] = {0, REG_ATC, REG_VELOCITY, REG_SUPERVISOR, REG_ATC | REG_VELOCITY};
    const char *keep = registry_kernel(w->r);
    size_t k, q;
    int i, bad = 0, kernels = 0;
    w->dup = w->self = 0;
    T_EQ_INT(registry_check(w->r), 0);
    for (k = 0; k < sizeof KERNELS / sizeof KERNELS[0]; k++) {
        if (registry_set_kernel(w->r, KERNELS[k]) != 0)
            continue;
        kernels++;
        for (i = 0; i < w->n; i++) {
            if (w->s[i] == NULL || (sample && pick((unsigned)sample) != 0))
                continue;
            for (q = 0; q < sizeof needs / sizeof needs[0]; q++)
                bad += check_sender(w, w->s[i], needs[q]);
        }
    }
    T_ASSERT(kernels >= 1);
    T_EQ_INT(bad, 0);
    T_EQ_INT(w->dup, 0);
    T_EQ_INT(w->self, 0);
    T_EQ_INT(registry_set_kernel(w->r, keep), 0);
}

static double rand_lat(void)
{
    double u = uniform();
    if (u < 0.04)
        return 90.0 - uniform() * 0.5; /* at and around the poles */
    if (u < 0.08)
        return -90.0 + uniform() * 0.5;
    if (u < 0.10)
        return u < 0.09 ? 90.0 : -90.0;
    return uniform() * 170.0 - 85.0;
}

static double rand_lon(void)
{
    double u = uniform();
    if (u < 0.10)
        return 180.0 - uniform() * 2.0; /* both sides of the antimeridian */
    if (u < 0.20)
        return -180.0 + uniform() * 2.0;
    if (u < 0.22)
        return u < 0.21 ? 180.0 : -180.0;
    return uniform() * 360.0 - 180.0;
}

static double rand_range(void)
{
    static const double nm[] = {0, 5, 20, 50, 50, 50, 100, 150, 300, 600, 1500, 5000};
    return nm[pick(sizeof nm / sizeof nm[0])] * METERS_PER_NM;
}

static void test_random_world(void)
{
    world w;
    int i, step;
    T_CASE("registry: random world matches the reference");
    world_init(&w);
    T_ASSERT(w.r != NULL);
    for (i = 0; i < 700; i++) {
        int atc = uniform() < 0.25;
        session *s = world_add(&w, atc, uniform() < 0.6 ? 101 : 100, uniform() < 0.1 ? 11 : 1, rand_lat(), rand_lon(),
                               atc ? rand_range() : 50.0 * METERS_PER_NM);
        if (atc && uniform() < 0.3) {
            int k, n = 1 + (int)pick(FSD_MAX_SEC_CENTERS);
            for (k = 0; k < n; k++)
                T_EQ_INT(registry_set_secondary(w.r, s, k, rand_lat(), rand_lon()), 0);
        }
    }
    check_world(&w, 0);

    T_CASE("registry: moves, range changes, secondary centres and removals keep it right");
    for (step = 0; step < 12; step++) {
        for (i = 0; i < w.n; i++) {
            session *s = w.s[i];
            double u = uniform();
            if (s == NULL)
                continue;
            if (u < 0.5) { /* a small step, usually within the cell */
                double lat = s->lat + (uniform() - 0.5) * 0.4, lon = s->lon + (uniform() - 0.5) * 0.4;
                lat = lat > 90.0 ? 90.0 : lat < -90.0 ? -90.0 : lat;
                lon = lon > 180.0 ? lon - 360.0 : lon < -180.0 ? lon + 360.0 : lon;
                T_EQ_INT(registry_update_position(w.r, s, lat, lon, s->range_m), 0);
            } else if (u < 0.65) { /* anywhere */
                T_EQ_INT(registry_update_position(w.r, s, rand_lat(), rand_lon(), s->range_m), 0);
            } else if (u < 0.75 && s->is_atc) { /* a new range, which moves its secondary centres too */
                T_EQ_INT(registry_update_position(w.r, s, s->lat, s->lon, rand_range()), 0);
            } else if (u < 0.80 && s->is_atc) {
                T_EQ_INT(registry_set_secondary(w.r, s, (int)pick(FSD_MAX_SEC_CENTERS), rand_lat(), rand_lon()), 0);
            } else if (u < 0.84) {
                registry_remove(w.r, s);
                T_ASSERT(registry_find(w.r, slice_make(s->callsign, s->callsign_len)) == NULL);
                free(s);
                w.s[i] = NULL;
            }
        }
        check_world(&w, 3);
    }
    world_free(&w);
}

static void test_crowd(void)
{
    world w;
    int i;
    T_CASE("registry: a crowded airport (one cell, several blocks) matches the reference");
    world_init(&w);
    for (i = 0; i < 1100; i++)
        world_add(&w, 0, i % 3 ? 101 : 100, 1, 51.47 + (uniform() - 0.5) * 0.3, -0.45 + (uniform() - 0.5) * 0.3,
                  50.0 * METERS_PER_NM);
    for (i = 0; i < 40; i++)
        world_add(&w, 1, 100, 5, 51.47 + (uniform() - 0.5) * 3.0, -0.45 + (uniform() - 0.5) * 3.0, rand_range());
    check_world(&w, 40);
    /* Empty most of the cell again: blocks shrink and entries move. */
    for (i = 0; i < 1000; i++) {
        registry_remove(w.r, w.s[i]);
        free(w.s[i]);
        w.s[i] = NULL;
    }
    check_world(&w, 0);
    world_free(&w);
}

typedef struct {
    int n;
    session *last;
} count_ctx;

static void count_visit(session *from, session *to, void *ctx)
{
    count_ctx *c = ctx;
    (void)from;
    c->n++;
    c->last = to;
}

static int in_range(world *w, session *a, session *b)
{
    memset(w->seen, 0, sizeof w->seen);
    registry_each_in_range(w->r, a, 0, mark, w);
    return w->seen[b->cid];
}

static void test_edges(void)
{
    world w;
    session *a, *b, *c, *pole, *far_c, *ctr, *sup;
    count_ctx cc;
    double nm = METERS_PER_NM;

    T_CASE("registry: range is symmetric and wraps at the antimeridian");
    world_init(&w);
    a = world_add(&w, 0, 101, 1, 10.0, 179.8, 50 * nm);
    b = world_add(&w, 0, 100, 1, 10.0, -179.8, 50 * nm); /* 0.4 degrees away across the line */
    c = world_add(&w, 0, 100, 1, 10.0, 176.0, 50 * nm);  /* 3.8 degrees: out of range */
    T_EQ_INT(in_range(&w, a, b), 1);
    T_EQ_INT(in_range(&w, b, a), 1);
    T_EQ_INT(in_range(&w, a, c), 0);
    T_EQ_INT(in_range(&w, c, a), 0);
    /* 180 and -180 are one meridian. */
    T_EQ_INT(registry_update_position(w.r, a, 10.0, 180.0, 50 * nm), 0);
    T_EQ_INT(registry_update_position(w.r, b, 10.0, -180.0, 50 * nm), 0);
    T_EQ_INT(in_range(&w, a, b), 1);

    T_CASE("registry: boxes touch at twice the range, north-south");
    T_EQ_INT(registry_update_position(w.r, a, 0.0, 20.0, 50 * nm), 0);
    T_EQ_INT(registry_update_position(w.r, b, 1.60, 20.0, 50 * nm), 0); /* 96 nm */
    T_EQ_INT(registry_update_position(w.r, c, 1.72, 20.0, 50 * nm), 0); /* 103 nm */
    T_EQ_INT(in_range(&w, a, b), 1);
    T_EQ_INT(in_range(&w, a, c), 0);

    T_CASE("registry: a box at a pole spans every longitude");
    pole = world_add(&w, 0, 100, 1, 90.0, 0.0, 50 * nm);
    far_c = world_add(&w, 0, 100, 1, 89.0, 180.0, 50 * nm);
    T_EQ_INT(in_range(&w, pole, far_c), 1);
    T_EQ_INT(in_range(&w, far_c, pole), 1);
    T_EQ_INT(in_range(&w, pole, a), 0);

    T_CASE("registry: a zero range still meets a box that covers it");
    ctr = world_add(&w, 1, 100, 5, 40.0, -100.0, 0.0);
    T_EQ_INT(registry_update_position(w.r, a, 41.0, -100.0, 50 * nm), 0); /* 60 nm north */
    T_EQ_INT(in_range(&w, ctr, a), 0);
    T_EQ_INT(registry_update_position(w.r, a, 40.5, -100.0, 50 * nm), 0); /* 30 nm north */
    T_EQ_INT(in_range(&w, ctr, a), 1);
    T_EQ_INT(in_range(&w, a, ctr), 1);

    T_CASE("registry: a secondary centre extends range, and is visited once");
    T_EQ_INT(registry_update_position(w.r, ctr, 40.0, -100.0, 300 * nm), 0);
    T_EQ_INT(registry_update_position(w.r, b, 40.0, -60.0, 50 * nm), 0); /* far east of the primary */
    T_EQ_INT(in_range(&w, ctr, b), 0);
    T_EQ_INT(registry_set_secondary(w.r, ctr, 0, 40.0, -62.0), 0);
    T_EQ_INT(in_range(&w, ctr, b), 1);
    T_EQ_INT(in_range(&w, b, ctr), 1);
    /* a is within both the primary and a second secondary centre. */
    T_EQ_INT(registry_set_secondary(w.r, ctr, 1, 40.2, -100.2), 0);
    w.dup = 0;
    T_EQ_INT(in_range(&w, ctr, a), 1);
    T_EQ_INT(in_range(&w, a, ctr), 1);
    T_EQ_INT(w.dup, 0);
    /* A smaller range shrinks every centre's box. */
    T_EQ_INT(registry_update_position(w.r, ctr, 40.0, -100.0, 20 * nm), 0);
    T_EQ_INT(in_range(&w, ctr, b), 0);
    T_EQ_INT(registry_check(w.r), 0);

    T_CASE("registry: audiences");
    sup = world_add(&w, 1, 101, 11, 40.1, -100.1, 100 * nm);
    cc.n = 0;
    registry_each_in_range(w.r, a, REG_ATC, count_visit, &cc);
    T_EQ_INT(cc.n, 2); /* ctr and sup */
    cc.n = 0;
    registry_each_in_range(w.r, a, REG_VELOCITY, count_visit, &cc);
    T_EQ_INT(cc.n, 1);
    T_ASSERT(cc.last == sup);
    cc.n = 0;
    registry_each(w.r, a, REG_SUPERVISOR, count_visit, &cc);
    T_EQ_INT(cc.n, 1);
    cc.n = 0;
    registry_each(w.r, a, 0, count_visit, &cc);
    T_EQ_INT(cc.n, w.n - 1);
    cc.n = 0;
    registry_each(w.r, a, REG_ATC, count_visit, &cc);
    T_EQ_INT(cc.n, 2);

    T_CASE("registry: callsigns");
    T_ASSERT(registry_find(w.r, slice_cstr("P0000")) == a);
    T_ASSERT(registry_find(w.r, slice_cstr("p0000")) == NULL); /* case-sensitive */
    T_EQ_INT(registry_add(w.r, a), REG_ERR_IN_USE);
    T_EQ_INT(registry_count(w.r), w.n);
    registry_remove(w.r, a);
    T_ASSERT(registry_find(w.r, slice_cstr("P0000")) == NULL);
    T_EQ_INT(registry_add(w.r, a), 0); /* files it where it was */
    T_EQ_INT(in_range(&w, a, ctr), 1);
    T_EQ_INT(registry_check(w.r), 0);
    world_free(&w);
}

static void test_many_callsigns(void)
{
    world w;
    int i;
    T_CASE("registry: the callsign table grows and survives removals");
    world_init(&w);
    for (i = 0; i < MAX_W; i++)
        world_add(&w, 0, 100, 1, 0.0, 0.0, 0.0);
    T_EQ_INT(registry_count(w.r), MAX_W);
    for (i = 0; i < MAX_W; i += 2) {
        registry_remove(w.r, w.s[i]);
        free(w.s[i]);
        w.s[i] = NULL;
    }
    for (i = 1; i < MAX_W; i += 2)
        T_ASSERT(registry_find(w.r, slice_make(w.s[i]->callsign, w.s[i]->callsign_len)) == w.s[i]);
    T_EQ_INT(registry_check(w.r), 0);
    world_free(&w);
}

void suite_registry(void)
{
    test_edges();
    test_random_world();
    test_crowd();
    test_many_callsigns();
}

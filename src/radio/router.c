/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The voice router; see router.h.
 *
 * Channels. A hash leads from the channel to a dense array of its receivers,
 * blocks of eight as vectors want them: the place on the unit sphere, the
 * horizon at its height, whose radio it is. To find who may hear a
 * transmission scan() goes over all of them, a quarter of a nanosecond each.
 * A finer index gains nothing worth its upkeep: with a reach of 480 NM between
 * airliners the paths to those found cost far more than finding them. A
 * receiver at several sites is one entry, a ball around them.
 *
 * The bound is radio_reach_cm's, which takes too long to ask per receiver. It
 * is nearly the sum of the two horizons, so what it has on top (bound_of) is
 * kept in a table by the transmitter's height, frequency and kind.
 *
 * Positions. The array has copies, renewed by a sweep over all stations every
 * ROUTER_SWEEP_MS and whenever a station is looked at; the scan's bound is
 * wider by what an aircraft can do in between (DRIFT, CLIMB_CM). The copies
 * only choose candidates: each is then looked at where it is now (at most
 * POS_MS ago).
 *
 * Transmissions. A leg is a frequency that a station sends it on, from all the
 * sites of its radios there: the talker's own, and those of cross-coupled
 * stations (relays), with the quality these receive. A pass makes the list
 * anew: first the coupling stations in reach of the talker, then, with the
 * relays' legs known, everybody. Candidates come nearest first. Until a pass
 * has ended nobody is taken off the list for not being a candidate. Changes
 * (tuning, keying, leaving) touch the lists at once.
 *
 * Many sites. 64 at either end are 4,096 pairs of places for each frequency
 * the two have in common, and a hostile client brings 32 of those. No path is
 * better than free space without any noise that can be avoided (best_pair),
 * so the pairs are tried from the most promising on until none that is left
 * can do better: mostly one path, and the same result as all of them.
 *
 * Bounds. Nobody is to hold the loop up or to keep the others waiting, however
 * odd his radios. All work is counted (charge, spend), and a pass stops where
 * its budget ends, inside a station too (part), to go on there at the next
 * tick. A transmission that needs more than a turn goes on at the end of the
 * line, behind those that need less. What calls do beside the ticks comes out
 * of one allowance for all of them until the next tick (borrow). Nothing makes
 * a pass begin again before it has ended, and only so often a transmission's
 * pass is brought forward (restart).
 *
 * Every listener entry is also in a chain of its station's (rec.next, prev),
 * so whatever a station hears is found without looking for it. Pointers into
 * r->sta, r->tx and r->chan are only good until the array grows: in
 * router_station, tx_open and chan_get. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/cpu.h"
#include "radio/internal.h"
#include "radio/router.h"

#if defined(CPU_X86)
#include <immintrin.h>
#elif defined(CPU_NEON)
#include <arm_neon.h>
#endif

#define NONE UINT32_MAX
#define SLOT_BITS 20u
#define SLOT_MASK ((1u << SLOT_BITS) - 1u)
#define MAX_STATIONS SLOT_MASK
#define MAX_TX 60000u
#define NO_TX 0xffffu
#define MAX_KHZ 4000000u /* in Hz it must fit 32 bits */

#define POS_MS 250u      /* a position this old is not asked for again */
#define REUSE_AFTER 256u /* a dropped station's slot waits for this many others */
#define BATCH 256u
/* Work beside the paths, in receivers scanned: a third of a nanosecond. What
 * goes with one path of a budget is as much as a cheap path takes, on a smooth
 * earth or over terrain, so that an owner who has timed the one kind of work
 * is not surprised by the other. */
#define WORK_SMOOTH 256
#define WORK_TERRAIN 1024
#define WORK_LEAST 65536 /* of any budget: the search for candidates is in it */
#define WORK_STATION 256
#define WORK_QUICK 64
#define WORK_PASS 1024
#define WORK_LEG 64
#define WORK_DELETE 256
#define WORK_PAIR 4
#define WORK_CANDIDATE 16

/* A listener on one frequency always gets the PAIR_PATHS most promising pairs:
 * all there are between 64 sites and an aircraft; after STATION_PATHS on all
 * his frequencies a FEW each. What it takes beyond that to be sure of the best
 * pair, behind mountains, comes out of an allowance for everybody: EXTRA_MS
 * paths a millisecond, less than a tenth of a core, saved up to EXTRA_MOST.
 * That is two dozen times 64 sites with 64 a second. When it is used up, the
 * best of those few pairs have to do. */
#define PAIR_PATHS 64u
#define STATION_PATHS 512u
#define FEW_PATHS 4u
#define EXTRA_MS 100u
#define EXTRA_MOST 200000u
#define TURN 4096 /* paths, before others have their turn */
#define HURRY 8u  /* passes brought forward before one has to wait for the next refresh */
/* The best relays of a transmission; and no more receivers to go over for them than these. */
#define RELAY_LEGS 64u
#define RELAY_SCAN 200000u

#define EARTH_CM 637100000.0f
#define KM (1.0f / 6371.0f)
/* The farthest anything can have gone since its copy in a channel was made, at
 * most 2.5 s ago: 1,000 m/s over the ground and 100 m/s up. */
#define DRIFT (2.5f * KM)
#define CLIMB_CM 25000
#define TOP_CM 3048000 /* above 100,000 ft no bound is tried */
#define MAST_CM 1000   /* radio_path takes no antenna to be lower */
#define ANYWHERE 2.1f  /* more than the distance between any two places */

#define BLOCK 8u
#define SCAN_BLOCKS 64u /* at a time */

#define SPOTS 72u        /* a station's sites and its own place, in eights */
#define NO_KEY 1e6f       /* no pair has one as large */
#define TOP_MARGIN 0.1f  /* dB: what the paths' and our arithmetic may differ by */
#define BANDS 64u

/* The table of the bound: eight steps of frequency an octave from 30 MHz. */
#define BOUND_STEPS 58u
#define BOUND_ALTS 10u
#define BOUND_MARGIN (6.0f * KM) /* it is smooth between the table's points: a few km at most */

#define REF_INDEX_SHIFT SLOT_BITS
#define REF_COUPLER 0x80000000u /* its station couples */
#define REF_ALONE 0x40000000u   /* where the station is, and its only receiver on the channel */

#if defined(__GNUC__) || defined(__clang__)
#define PREFETCH(p) __builtin_prefetch(p)
#else
#define PREFETCH(p) ((void)(p))
#endif
#define AHEAD 12u /* stations: the array is far larger than a cache */

/* ---- types ------------------------------------------------------------------ */

typedef struct {
    radio_pos p;
    float x, y, z; /* unit vector */
    float h;       /* horizon(p.alt_cm) */
} place;

/* All sites of a radio, or the one place of an aircraft. */
typedef struct {
    float x, y, z, rad; /* rad < 0: no place at all */
    int32_t alt_cm;     /* the highest */
} ball;

typedef struct {
    uint64_t sites; /* bit per site; 0: at the station's position */
    uint32_t khz;   /* channel; 0: switched off */
    uint32_t chan;  /* where it receives, or NONE */
    uint32_t at;    /* its entry there */
    uint8_t index, flags, group;
    ball b;         /* of its sites */
} radio;

typedef struct {
    void *user;
    radio *rad;
    place *site;
    place pos;
    uint32_t pos_ms;
    uint32_t tx_mask; /* radios that transmit now */
    uint32_t couples; /* receiving radios that others in their group repeat */
    uint32_t next;    /* free list */
    uint32_t rev;     /* another one after each change of radios, sites, keys; no two stations have the same */
    uint16_t tx;      /* its transmission, or NO_TX */
    uint16_t heard;   /* the first transmission it hears, or NO_TX */
    uint16_t gen;
    uint8_t nrad, nsite;
    uint8_t used, asked, have;
    uint8_t moving;   /* a receiver is at pos */
} station;

typedef struct {
    float x[BLOCK], y[BLOCK], z[BLOCK];
    float h[BLOCK];     /* horizon and the ball's radius; far below 0: out of everybody's reach */
    uint32_t rx[BLOCK]; /* slot, radio index, REF_... */
} block;

typedef struct {
    uint32_t tx, leg;
    uint32_t sta; /* the leg's */
} legref;

typedef struct {
    uint32_t khz;
    uint32_t n, nblock, reserved;
    block *b;
    uint32_t nleg, capleg;
    legref *leg; /* transmissions on it */
    uint32_t next;
} chan;

typedef struct {
    uint32_t sta, khz, chan, at; /* at: its place in chan.leg */
    uint32_t mask;  /* the radios of the station that it is, by index */
    uint64_t sites; /* of all of them; 0: where the station is */
    uint32_t rev;   /* the station's when b and reach were made, 0: they have to be */
    float reach;
    ball b;
    uint8_t q;      /* relays: the quality it goes out with */
} leg;

/* A coupling station as the talker reaches it: what comes in and what goes
 * out, by radio index. */
typedef struct {
    uint32_t slot, rev;
    uint32_t legs; /* of those that go out as one leg, the first */
    uint8_t q[ROUTER_RADIOS], out[ROUTER_RADIOS];
} relay;

typedef struct {
    uint32_t open, direct;
    uint8_t q[ROUTER_RADIOS]; /* 0 where not open */
} result;

/* A station that is looked at, up to where a budget ended. */
typedef struct {
    uint32_t slot;                /* or NONE */
    uint32_t rev, from_rev, legs; /* the listener's, the talker's, the transmission's: all as they were, or it begins anew */
    uint32_t group, stage;
    uint32_t paths;               /* before this stage */
    uint32_t done;                /* pairs of this stage */
    float key;                    /* the last one's */
    uint32_t ties;                /* and how many had the same */
    float snr;                    /* the best of them */
    result res;
} part;

/* Beside each router_listener. */
typedef struct {
    uint32_t open;   /* radios that hear it, by index */
    uint32_t direct; /* those that hear the talker itself */
    uint32_t stamp;
    uint16_t next, prev; /* the station's chain: transmissions */
} rec;

enum { PASS_START, PASS_COUPLERS, PASS_ALL, PASS_END };
/* Q_LONG: those that have had their turn. */
enum { Q_NEW, Q_SOON, Q_DUE, Q_LONG, Q_COUNT };

typedef struct {
    uint32_t sta;
    uint32_t nleg, capleg;
    leg *leg;
    router_listener *l; /* one allocation: l, x, map */
    rec *x;
    uint32_t *map; /* index + 1 into l, by slot */
    uint32_t n, cap, map_bits;
    uint32_t nrel, caprel;
    relay *rel; /* during a pass */
    uint32_t nwork, capwork, work_at;
    uint32_t *work; /* what an interrupted pass has left: slots */
    part part;
    uint32_t rev;   /* another one after each change of its legs */
    uint32_t stamp, seen, due;
    uint32_t prev, next;
    int32_t turn;   /* what is left of it */
    uint16_t num;
    uint8_t used, phase, queue;
    uint8_t whole;  /* its first list is */
    uint8_t again;  /* something changed during the pass */
    uint8_t hurry;  /* passes brought forward lately */
} tx;

typedef struct {
    uint32_t k, v;
} ient;

/* Places of one end, as columns. */
typedef struct {
    uint32_t n;
    float x[SPOTS], y[SPOTS], z[SPOTS];
    float lim[SPOTS]; /* its part in how far they may be apart */
    float up[SPOTS];  /* height, in earth radii */
    float w[SPOTS];   /* transmitter: 1 over its power; receiver: its noise, at the least */
    const place *at[SPOTS];
} spots;

/* What free space and the radios are on a frequency. */
typedef struct {
    uint32_t khz;
    float w[2];   /* spots.w of an aircraft that sends, and of a ground station */
    float fixed;  /* dB from key to SNR */
    radio_band b;
} band;

/* Radios of a listener that hear the same: one frequency, the same sites. */
typedef struct {
    uint32_t khz, mask;
    const radio *a; /* one of them */
} group;

struct radio_router {
    const terrain *t;
    radio_env env;
    int have_env;
    router_pos_fn pos;
    void *pos_ctx;
    router_change_fn change;
    void *change_ctx;
    router_realloc_fn alloc;
    void *alloc_ctx;
    size_t memory;
    uint32_t now, swept_ms, sweep_at, sweep_rest;
    int ticked;

    station *sta;
    uint32_t nsta, capsta, nfree, free_head, free_tail, nlive, nradios;
    /* Scratch, a place per station: one allocation. */
    uint32_t *mark, *cand, *sorted;
    const uint32_t *list; /* cand or sorted: refs */
    uint8_t *ring;
    uint32_t token;

    chan *chan;
    uint32_t nchan, capchan, chan_free;
    ient *map; /* channel kHz -> chan */
    uint32_t map_n, map_bits;

    tx *tx;
    uint32_t ntx, captx, tx_free, tx_live;
    struct { uint32_t head, tail; } q[Q_COUNT];
    uint32_t next_num;
    uint32_t nlisten;

    size_t left; /* paths */
    int64_t work, full;
    int64_t per_path; /* WORK_SMOOTH or WORK_TERRAIN */
    size_t given, spare; /* borrow */
    uint32_t extra;      /* paths */
    uint32_t rev;
    int scalar;
    /* The one place and channel a transmission comes from, for quick(). */
    const place *one;
    uint32_t khz;
    float reach;

    /* Pairs of places: from by to, or the other way round if turned. */
    spots from, to;
    uint32_t from_rev, from_khz, from_n; /* the sites that from has already */
    uint64_t from_sites;
    int turned;
    uint32_t nkey;
    float key[SPOTS][SPOTS], least[SPOTS];
    group group[ROUTER_RADIOS];
    band band[BANDS];
    struct {
        uint32_t n;
        uint32_t slot[BATCH];
        uint8_t index[BATCH];
        radio_pos rx[BATCH];
        radio_link out[BATCH];
    } batch;

    float bound[BOUND_STEPS][2][BOUND_ALTS]; /* 0: not asked yet */
    uint64_t paths, refreshes, candidates, no_memory, worked;
    uint16_t by_num[65536];
};

/* ---- memory ----------------------------------------------------------------- */

static void *std_realloc(void *ctx, void *p, size_t n)
{
    (void)ctx;
    if (n == 0) {
        free(p);
        return NULL;
    }
    return realloc(p, n);
}

static void *mem(radio_router *r, void *p, size_t old, size_t n)
{
    void *q;
    if (n == 0) {
        if (p != NULL) {
            r->alloc(r->alloc_ctx, p, 0);
            r->memory -= old;
        }
        return NULL;
    }
    q = r->alloc(r->alloc_ctx, p, n);
    if (q == NULL) {
        r->no_memory++;
        return NULL;
    }
    r->memory += n - old;
    return q;
}

/* p with room for need elements, or NULL and p as it was. */
static void *grown(radio_router *r, void *p, uint32_t *cap, uint32_t need, size_t elem)
{
    uint32_t n = *cap + *cap / 2u;
    void *q;
    if (need <= *cap)
        return p;
    if (n < need)
        n = need;
    if (n < 4u)
        n = 4u;
    q = mem(r, p, *cap * elem, n * elem);
    if (q != NULL)
        *cap = n;
    return q;
}

static uint32_t hash(uint32_t k, uint32_t bits) { return (k * 2654435769u) >> (32u - bits); }

/* ---- channels: hash ---------------------------------------------------------- */

static uint32_t chan_find(const radio_router *r, uint32_t khz)
{
    uint32_t i, mask;
    if (r->map_n == 0)
        return NONE;
    mask = (1u << r->map_bits) - 1u;
    for (i = hash(khz, r->map_bits); r->map[i].k != 0; i = (i + 1u) & mask)
        if (r->map[i].k == khz)
            return r->map[i].v;
    return NONE;
}

static void chan_map_put(ient *m, uint32_t bits, uint32_t k, uint32_t v)
{
    uint32_t i = hash(k, bits), mask = (1u << bits) - 1u;
    while (m[i].k != 0)
        i = (i + 1u) & mask;
    m[i].k = k;
    m[i].v = v;
}

static int chan_map_room(radio_router *r)
{
    uint32_t bits = r->map ? r->map_bits + 1u : 6u, i;
    ient *m;
    if (r->map != NULL && (r->map_n + 1u) * 4u <= (3u << r->map_bits))
        return 0;
    m = mem(r, NULL, 0, sizeof *m << bits);
    if (m == NULL)
        return -1;
    memset(m, 0, sizeof *m << bits);
    if (r->map != NULL) {
        for (i = 0; i < 1u << r->map_bits; i++)
            if (r->map[i].k != 0)
                chan_map_put(m, bits, r->map[i].k, r->map[i].v);
        mem(r, r->map, sizeof *m << r->map_bits, 0);
    }
    r->map = m;
    r->map_bits = bits;
    return 0;
}

static void chan_map_del(radio_router *r, uint32_t khz)
{
    uint32_t mask = (1u << r->map_bits) - 1u, i = hash(khz, r->map_bits), j;
    while (r->map[i].k != khz)
        i = (i + 1u) & mask;
    for (j = (i + 1u) & mask; r->map[j].k != 0; j = (j + 1u) & mask) {
        uint32_t home = hash(r->map[j].k, r->map_bits);
        if (((j - home) & mask) >= ((j - i) & mask)) {
            r->map[i] = r->map[j];
            i = j;
        }
    }
    r->map[i].k = 0;
    r->map_n--;
}

/* The channel's slot, made if need be; NONE: out of memory. */
static uint32_t chan_get(radio_router *r, uint32_t khz)
{
    uint32_t c = chan_find(r, khz);
    if (c != NONE)
        return c;
    if (chan_map_room(r) != 0)
        return NONE;
    c = r->chan_free;
    if (c != NONE) {
        r->chan_free = r->chan[c].next;
    } else {
        chan *n = grown(r, r->chan, &r->capchan, r->nchan + 1u, sizeof *n);
        if (n == NULL)
            return NONE;
        r->chan = n;
        c = r->nchan++;
    }
    memset(&r->chan[c], 0, sizeof r->chan[c]);
    r->chan[c].khz = khz;
    chan_map_put(r->map, r->map_bits, khz, c);
    r->map_n++;
    return c;
}

/* Gives an unused channel back. */
static void chan_gc(radio_router *r, uint32_t ci)
{
    chan *c = &r->chan[ci];
    if (c->khz == 0 || c->n || c->nleg || c->reserved)
        return;
    chan_map_del(r, c->khz);
    mem(r, c->b, c->nblock * sizeof *c->b, 0);
    mem(r, c->leg, c->capleg * sizeof *c->leg, 0);
    memset(c, 0, sizeof *c);
    c->next = r->chan_free;
    r->chan_free = ci;
}

static void block_clear(block *b, uint32_t i)
{
    b->x[i] = b->y[i] = b->z[i] = 0.0f;
    b->h[i] = -1e9f;
    b->rx[i] = 0;
}

/* Room for one more receiver, kept until entry_add takes it. */
static int chan_reserve(radio_router *r, uint32_t ci)
{
    chan *c = &r->chan[ci];
    uint32_t need = (c->n + c->reserved + BLOCK) / BLOCK, old = c->nblock, i;
    if (need > old) {
        block *b = grown(r, c->b, &c->nblock, need, sizeof *b);
        if (b == NULL)
            return -1;
        c->b = b;
        for (i = old * BLOCK; i < c->nblock * BLOCK; i++)
            block_clear(&b[i / BLOCK], i % BLOCK);
    }
    c->reserved++;
    return 0;
}

/* ---- places ------------------------------------------------------------------ */

/* 1.23 NM times the square root of the height in feet, in earth radii. */
static float horizon(int32_t alt_cm) { return 6.4764e-5f * sqrtf((float)(alt_cm > MAST_CM ? alt_cm : MAST_CM)); }

static void place_set(place *l, const radio_pos *p)
{
    const float turn = 1.46291808e-9f; /* 2 pi / 2^32 */
    float lat = (float)(p->lat < 0x80000000u ? p->lat : 0x80000000u) * turn; /* from the south pole */
    float lon = (float)p->lon * turn, c = sinf(lat);
    l->p = *p;
    l->x = c * cosf(lon);
    l->y = c * sinf(lon);
    l->z = -cosf(lat);
    l->h = horizon(p->alt_cm);
}

static float dist2(const place *a, const place *b)
{
    float x = a->x - b->x, y = a->y - b->y, z = a->z - b->z;
    return x * x + y * y + z * z;
}

static uint64_t all_sites(const station *s) { return s->nsite >= 64u ? ~(uint64_t)0 : ((uint64_t)1 << s->nsite) - 1u; }

static void ball_of(const station *s, uint64_t sites, ball *b)
{
    uint64_t m = sites & all_sites(s);
    float lo[3] = {2.0f, 2.0f, 2.0f}, hi[3] = {-2.0f, -2.0f, -2.0f}, rad = 0.0f;
    place mid;
    unsigned i;
    b->rad = -1.0f;
    b->x = b->y = b->z = 0.0f;
    b->alt_cm = INT32_MIN;
    if (m == 0)
        return;
    for (i = 0; i < s->nsite; i++) {
        const place *l = &s->site[i];
        if (!(m >> i & 1u))
            continue;
        lo[0] = fminf(lo[0], l->x), hi[0] = fmaxf(hi[0], l->x);
        lo[1] = fminf(lo[1], l->y), hi[1] = fmaxf(hi[1], l->y);
        lo[2] = fminf(lo[2], l->z), hi[2] = fmaxf(hi[2], l->z);
        if (l->p.alt_cm > b->alt_cm)
            b->alt_cm = l->p.alt_cm;
    }
    mid.x = (lo[0] + hi[0]) / 2.0f;
    mid.y = (lo[1] + hi[1]) / 2.0f;
    mid.z = (lo[2] + hi[2]) / 2.0f;
    for (i = 0; i < s->nsite; i++)
        if (m >> i & 1u)
            rad = fmaxf(rad, dist2(&mid, &s->site[i]));
    rad = sqrtf(rad) + 1e-6f;
    if (rad > 1.0f) { /* round the globe: the earth itself */
        mid.x = mid.y = mid.z = 0.0f;
        rad = 1.0f;
    }
    b->x = mid.x;
    b->y = mid.y;
    b->z = mid.z;
    b->rad = rad;
}

/* The balls of n radios' sites. Many have the same ones. */
static void balls_of(const station *s, radio *a, size_t n)
{
    size_t i, k;
    for (i = 0; i < n; i++) {
        for (k = 0; k < i && a[k].sites != a[i].sites; k++) {
        }
        if (k < i)
            a[i].b = a[k].b;
        else
            ball_of(s, a[i].sites, &a[i].b);
    }
}

/* a grows until b is in it. */
static void ball_join(ball *a, const ball *b)
{
    float x = b->x - a->x, y = b->y - a->y, z = b->z - a->z, d = sqrtf(x * x + y * y + z * z), rad, f;
    if (b->alt_cm > a->alt_cm)
        a->alt_cm = b->alt_cm;
    if (d + b->rad <= a->rad)
        return;
    if (d + a->rad <= b->rad) {
        rad = b->rad;
        f = 1.0f;
    } else {
        rad = (d + a->rad + b->rad) / 2.0f + 1e-6f;
        f = (rad - a->rad) / d;
    }
    a->x += f * x;
    a->y += f * y;
    a->z += f * z;
    a->rad = rad;
}

/* -1: nowhere. */
static int ball_get(const station *s, const radio *a, ball *b)
{
    if (a->sites) {
        *b = a->b;
        return b->rad < 0.0f ? -1 : 0;
    }
    if (!s->have)
        return -1;
    b->x = s->pos.x;
    b->y = s->pos.y;
    b->z = s->pos.z;
    b->rad = 0.0f;
    b->alt_cm = s->pos.p.alt_cm;
    return 0;
}

static radio *radio_at(const station *s, uint32_t index)
{
    unsigned i;
    for (i = 0; i < s->nrad; i++)
        if (s->rad[i].index == index)
            return &s->rad[i];
    return NULL;
}

static int hears(const radio *a) { return (a->flags & ROUTER_RX) && a->khz != 0; }

/* ---- receivers of a channel --------------------------------------------------- */

static void entry_place(radio_router *r, const station *s, const radio *a)
{
    block *k = &r->chan[a->chan].b[a->at / BLOCK];
    uint32_t i = a->at % BLOCK;
    ball b;
    k->x[i] = k->y[i] = k->z[i] = 0.0f;
    k->h[i] = -1e9f;
    if (ball_get(s, a, &b) != 0)
        return;
    k->x[i] = b.x;
    k->y[i] = b.y;
    k->z[i] = b.z;
    k->h[i] = b.alt_cm > TOP_CM ? ANYWHERE : horizon(b.alt_cm + (a->sites ? 0 : CLIMB_CM)) + b.rad;
}

/* REF_ALONE and the radio's index, if the station has one receiver on the
 * channel and that is where the station is; REF_COUPLER if it couples. */
static uint32_t alone(const station *s, uint32_t khz)
{
    uint32_t ref = 0;
    unsigned i, n = 0;
    for (i = 0; i < s->nrad; i++)
        if (hears(&s->rad[i]) && s->rad[i].khz == khz) {
            n++;
            ref = s->rad[i].sites ? 0u : (uint32_t)s->rad[i].index << REF_INDEX_SHIFT | REF_ALONE;
        }
    return (n == 1u ? ref : 0u) | (s->couples ? REF_COUPLER : 0u);
}

static void entry_ref(radio_router *r, uint32_t slot, const radio *a)
{
    const station *s = &r->sta[slot];
    r->chan[a->chan].b[a->at / BLOCK].rx[a->at % BLOCK] =
        slot | (uint32_t)a->index << REF_INDEX_SHIFT | (s->couples ? REF_COUPLER : 0u) |
        (alone(s, a->khz) & REF_ALONE);
}

/* chan_reserve came first. */
static void entry_add(radio_router *r, uint32_t slot, radio *a)
{
    chan *c = &r->chan[a->chan];
    a->at = c->n++;
    c->reserved--;
    entry_ref(r, slot, a);
    entry_place(r, &r->sta[slot], a);
}

static void entry_del(radio_router *r, radio *a)
{
    chan *c = &r->chan[a->chan];
    uint32_t last = --c->n, i = a->at % BLOCK, j = last % BLOCK;
    block *to = &c->b[a->at / BLOCK], *from = &c->b[last / BLOCK];
    if (a->at != last) {
        uint32_t ref = from->rx[j];
        to->x[i] = from->x[j];
        to->y[i] = from->y[j];
        to->z[i] = from->z[j];
        to->h[i] = from->h[j];
        to->rx[i] = ref;
        radio_at(&r->sta[ref & SLOT_MASK], (ref >> REF_INDEX_SHIFT) & 31u)->at = a->at;
    }
    block_clear(from, j);
    if (c->nblock > 4u && c->reserved == 0 && c->n / BLOCK + 1u <= c->nblock / 4u) {
        uint32_t n = c->nblock / 2u;
        block *b = mem(r, c->b, c->nblock * sizeof *b, n * sizeof *b);
        if (b != NULL) {
            c->b = b;
            c->nblock = n;
        }
    }
    chan_gc(r, a->chan);
    a->chan = NONE;
}

/* ---- the scan ------------------------------------------------------------------ */

/* The receivers of n blocks within reach (and their own h) of a place: ref and
 * the squared distance, packed; how many. There is room for BLOCK more than
 * there are receivers. Plain C: what the vector versions are measured by, and
 * for processors without them. Results may differ in the last bit of the
 * distance, which the margins of the bound cover. */
static uint32_t scan_c(const block *b, uint32_t n, const ball *at, float reach, uint32_t *ref, float *d2)
{
    uint32_t out = 0, k, i;
    for (k = 0; k < n; k++)
        for (i = 0; i < BLOCK; i++) {
            float x = b[k].x[i] - at->x, y = b[k].y[i] - at->y, z = b[k].z[i] - at->z;
            float d = x * x + y * y + z * z, lim = b[k].h[i] + reach;
            ref[out] = b[k].rx[i];
            d2[out] = d;
            out += (uint32_t)((lim > 0.0f) & (d <= lim * lim));
        }
    return out;
}

#if defined(CPU_X86)
CPU_AVX2 static uint32_t scan_avx2(const block *b, uint32_t n, const ball *at, float reach, uint32_t *ref, float *d2)
{
    /* The lanes of a mask's bits, packed to the left, four at a time. */
    static const uint32_t PACK[16][4] = {{0, 0, 0, 0}, {0, 0, 0, 0}, {1, 0, 0, 0}, {0, 1, 0, 0},
                                         {2, 0, 0, 0}, {0, 2, 0, 0}, {1, 2, 0, 0}, {0, 1, 2, 0},
                                         {3, 0, 0, 0}, {0, 3, 0, 0}, {1, 3, 0, 0}, {0, 1, 3, 0},
                                         {2, 3, 0, 0}, {0, 2, 3, 0}, {1, 2, 3, 0}, {0, 1, 2, 3}};
    const __m256 ax = _mm256_set1_ps(at->x), ay = _mm256_set1_ps(at->y), az = _mm256_set1_ps(at->z);
    const __m256 add = _mm256_set1_ps(reach), zero = _mm256_setzero_ps();
    uint32_t out = 0, k;
    for (k = 0; k < n; k++) {
        __m256 x = _mm256_sub_ps(_mm256_loadu_ps(b[k].x), ax), y = _mm256_sub_ps(_mm256_loadu_ps(b[k].y), ay);
        __m256 z = _mm256_sub_ps(_mm256_loadu_ps(b[k].z), az), lim = _mm256_add_ps(_mm256_loadu_ps(b[k].h), add);
        __m256 d = _mm256_fmadd_ps(z, z, _mm256_fmadd_ps(y, y, _mm256_mul_ps(x, x)));
        __m256 in = _mm256_and_ps(_mm256_cmp_ps(lim, zero, _CMP_GT_OQ),
                                  _mm256_cmp_ps(d, _mm256_mul_ps(lim, lim), _CMP_LE_OQ));
        unsigned m = (unsigned)_mm256_movemask_ps(in), lo = m & 15u, hi = m >> 4;
        __m128i p = _mm_loadu_si128((const __m128i *)(const void *)PACK[lo]);
        __m128i q = _mm_loadu_si128((const __m128i *)(const void *)PACK[hi]);
        _mm_storeu_ps((float *)(void *)(ref + out),
                      _mm_permutevar_ps(_mm_loadu_ps((const float *)(const void *)b[k].rx), p));
        _mm_storeu_ps(d2 + out, _mm_permutevar_ps(_mm256_castps256_ps128(d), p));
        out += (uint32_t)__builtin_popcount(lo);
        _mm_storeu_ps((float *)(void *)(ref + out),
                      _mm_permutevar_ps(_mm_loadu_ps((const float *)(const void *)(b[k].rx + 4)), q));
        _mm_storeu_ps(d2 + out, _mm_permutevar_ps(_mm256_extractf128_ps(d, 1), q));
        out += (uint32_t)__builtin_popcount(hi);
    }
    return out;
}
#elif defined(CPU_NEON)
#define L0 0, 1, 2, 3
#define L1 4, 5, 6, 7
#define L2 8, 9, 10, 11
#define L3 12, 13, 14, 15
static uint32_t scan_neon(const block *b, uint32_t n, const ball *at, float reach, uint32_t *ref, float *d2)
{
    /* The lanes of a mask's bits, packed to the left. */
    static const uint8_t PACK[16][16] = {
        {L0, L0, L0, L0}, {L0, L0, L0, L0}, {L1, L0, L0, L0}, {L0, L1, L0, L0}, {L2, L0, L0, L0}, {L0, L2, L0, L0},
        {L1, L2, L0, L0}, {L0, L1, L2, L0}, {L3, L0, L0, L0}, {L0, L3, L0, L0}, {L1, L3, L0, L0}, {L0, L1, L3, L0},
        {L2, L3, L0, L0}, {L0, L2, L3, L0}, {L1, L2, L3, L0}, {L0, L1, L2, L3}};
    static const uint32_t BIT[4] = {1, 2, 4, 8};
    const float32x4_t ax = vdupq_n_f32(at->x), ay = vdupq_n_f32(at->y), az = vdupq_n_f32(at->z);
    const float32x4_t add = vdupq_n_f32(reach);
    const uint32x4_t bit = vld1q_u32(BIT);
    uint32_t out = 0, k, i;
    for (k = 0; k < n; k++)
        for (i = 0; i < BLOCK; i += 4u) {
            float32x4_t x = vsubq_f32(vld1q_f32(b[k].x + i), ax), y = vsubq_f32(vld1q_f32(b[k].y + i), ay);
            float32x4_t z = vsubq_f32(vld1q_f32(b[k].z + i), az), lim = vaddq_f32(vld1q_f32(b[k].h + i), add);
            float32x4_t d = vfmaq_f32(vfmaq_f32(vmulq_f32(x, x), y, y), z, z);
            uint32x4_t in = vandq_u32(vcgtzq_f32(lim), vcleq_f32(d, vmulq_f32(lim, lim)));
            uint32_t m = vaddvq_u32(vandq_u32(in, bit));
            uint8x16_t p = vld1q_u8(PACK[m]);
            vst1q_u32(ref + out, vreinterpretq_u32_u8(vqtbl1q_u8(vreinterpretq_u8_u32(vld1q_u32(b[k].rx + i)), p)));
            vst1q_f32(d2 + out, vreinterpretq_f32_u8(vqtbl1q_u8(vreinterpretq_u8_f32(d), p)));
            out += (uint32_t)__builtin_popcount(m);
        }
    return out;
}
#undef L0
#undef L1
#undef L2
#undef L3
#endif

static uint32_t scan(const radio_router *r, const block *b, uint32_t n, const ball *at, float reach, uint32_t *ref,
                     float *d2)
{
    if (!r->scalar) {
#if defined(CPU_X86)
        if (cpu_has_avx2())
            return scan_avx2(b, n, at, reach, ref, d2);
#elif defined(CPU_NEON)
        return scan_neon(b, n, at, reach, ref, d2);
#endif
    }
    return scan_c(b, n, at, reach, ref, d2);
}

/* ---- positions ---------------------------------------------------------------- */

/* Asks for the station's position if what is known is old. */
static void pos_fresh(radio_router *r, station *s, int force)
{
    radio_pos p;
    unsigned i;
    if (s->asked && !force && r->now - s->pos_ms < POS_MS)
        return;
    s->asked = 1;
    s->pos_ms = r->now;
    memset(&p, 0, sizeof p);
    if (r->pos == NULL || r->pos(r->pos_ctx, s->user, &p) != 0) {
        if (!s->have)
            return;
        s->have = 0;
    } else {
        if (s->have && s->pos.p.lat == p.lat && s->pos.p.lon == p.lon && s->pos.p.alt_cm == p.alt_cm &&
            s->pos.p.ground == p.ground)
            return;
        s->have = 1;
        place_set(&s->pos, &p);
    }
    for (i = 0; s->moving && i < s->nrad; i++)
        if (s->rad[i].chan != NONE && s->rad[i].sites == 0)
            entry_place(r, s, &s->rad[i]);
}

static void legs_fresh(radio_router *r, const tx *t)
{
    uint32_t i;
    for (i = 0; i < t->nleg; i++)
        if (t->leg[i].sites == 0)
            pos_fresh(r, &r->sta[t->leg[i].sta], 0);
}

/* ---- the budget ----------------------------------------------------------------- */

static void charge(radio_router *r, size_t work)
{
    r->work -= (int64_t)work;
    r->worked += work;
}

/* What a path takes from the budget. */
static uint32_t cost(uint32_t khz) { return khz < 30000u ? ROUTER_HF_PATHS : 1u; }

static void spend(radio_router *r, uint32_t khz)
{
    size_t c = cost(khz);
    r->left = r->left > c ? r->left - c : 0u;
}

static void budget(radio_router *r, size_t paths)
{
    r->left = paths;
    r->work = r->full = (int64_t)(paths < 1u << 30 ? paths : 1u << 30) * r->per_path + WORK_LEAST;
}

/* What of a budget of so many paths is used up, by paths or by work. */
static size_t used(const radio_router *r, size_t paths)
{
    int64_t work = (r->full - r->work) / r->per_path;
    size_t n = paths - r->left;
    n = work > (int64_t)n ? (size_t)work : n;
    return n < paths ? n : paths;
}

/* For work beside the ticks, until repay(). 0: nothing is left of it. */
static int borrow(radio_router *r, size_t paths)
{
    r->given = paths < r->spare ? paths : r->spare;
    budget(r, r->given);
    return r->given > 0;
}

static void repay(radio_router *r)
{
    size_t n = used(r, r->given);
    r->spare = r->spare > n ? r->spare - n : 0u;
}

/* ---- a transmission's list ------------------------------------------------------ */

static uint32_t slot_of(const router_listener *l) { return l->station & SLOT_MASK; }

/* The map's cell of a slot, or NONE. */
static uint32_t cell_of(const tx *t, uint32_t slot)
{
    uint32_t i, mask;
    if (t->n == 0)
        return NONE;
    mask = (1u << t->map_bits) - 1u;
    for (i = hash(slot, t->map_bits); t->map[i] != 0; i = (i + 1u) & mask)
        if (slot_of(&t->l[t->map[i] - 1u]) == slot)
            return i;
    return NONE;
}

static uint32_t list_find(const tx *t, uint32_t slot)
{
    uint32_t c = cell_of(t, slot);
    return c == NONE ? NONE : t->map[c] - 1u;
}

static void map_put(tx *t, uint32_t slot, uint32_t i)
{
    uint32_t c = hash(slot, t->map_bits), mask = (1u << t->map_bits) - 1u;
    while (t->map[c] != 0)
        c = (c + 1u) & mask;
    t->map[c] = i + 1u;
}

static size_t list_bytes(uint32_t cap, uint32_t bits)
{
    return cap ? cap * (sizeof(router_listener) + sizeof(rec)) + (sizeof(uint32_t) << bits) : 0;
}

static int list_room(radio_router *r, tx *t, uint32_t need)
{
    uint32_t cap = t->cap + t->cap / 2u, bits = 3u, i;
    router_listener *l;
    if (need <= t->cap)
        return 0;
    if (cap < need)
        cap = need;
    if (cap < 6u)
        cap = 6u;
    while ((3u << bits) / 4u < cap)
        bits++;
    l = mem(r, NULL, 0, list_bytes(cap, bits));
    if (l == NULL)
        return -1;
    if (t->n) {
        memcpy(l, t->l, t->n * sizeof *l);
        memcpy(l + cap, t->x, t->n * sizeof *t->x);
    }
    mem(r, t->l, list_bytes(t->cap, t->map_bits), 0);
    t->l = l;
    t->x = (rec *)(void *)(l + cap);
    t->map = (uint32_t *)(void *)(t->x + cap);
    t->cap = cap;
    t->map_bits = bits;
    memset(t->map, 0, sizeof *t->map << bits);
    for (i = 0; i < t->n; i++)
        map_put(t, slot_of(&t->l[i]), i);
    return 0;
}

/* The listener is told, and leaves its station's chain. */
static void list_leave(radio_router *r, const tx *t, uint32_t i)
{
    uint32_t slot = slot_of(&t->l[i]);
    uint16_t next = t->x[i].next, prev = t->x[i].prev;
    if (r->change)
        r->change(r->change_ctx, t->num, &t->l[i], 0);
    if (prev != NO_TX)
        r->tx[prev].x[list_find(&r->tx[prev], slot)].next = next;
    else
        r->sta[slot].heard = next;
    if (next != NO_TX)
        r->tx[next].x[list_find(&r->tx[next], slot)].prev = prev;
}

/* All of them at once. */
static void list_end(radio_router *r, uint32_t ti)
{
    tx *t = &r->tx[ti];
    uint32_t i;
    for (i = t->n; i-- > 0;)
        list_leave(r, t, i);
    r->nlisten -= t->n;
    if (t->n)
        memset(t->map, 0, sizeof *t->map << t->map_bits);
    t->n = 0;
}

static void list_del(radio_router *r, uint32_t ti, uint32_t i)
{
    tx *t = &r->tx[ti];
    uint32_t slot = slot_of(&t->l[i]), mask = (1u << t->map_bits) - 1u, c, j, last = t->n - 1u;
    list_leave(r, t, i);
    c = cell_of(t, slot);
    for (j = (c + 1u) & mask; t->map[j] != 0; j = (j + 1u) & mask) {
        uint32_t home = hash(slot_of(&t->l[t->map[j] - 1u]), t->map_bits);
        if (((j - home) & mask) >= ((j - c) & mask)) {
            t->map[c] = t->map[j];
            c = j;
        }
    }
    t->map[c] = 0;
    if (i != last) {
        t->map[cell_of(t, slot_of(&t->l[last]))] = i + 1u;
        t->l[i] = t->l[last];
        t->x[i] = t->x[last];
    }
    t->n = last;
    r->nlisten--;
}

/* The best first; of equals the lowest index. */
static void heard_put(router_listener *l, uint8_t index, uint8_t q)
{
    unsigned i = l->n;
    while (i > 0 && (l->heard[i - 1u].quality < q || (l->heard[i - 1u].quality == q && l->heard[i - 1u].radio > index)))
        i--;
    if (i >= ROUTER_HEARD)
        return;
    if (l->n < ROUTER_HEARD)
        l->n++;
    memmove(&l->heard[i + 1u], &l->heard[i], (l->n - 1u - i) * sizeof l->heard[0]);
    l->heard[i].radio = index;
    l->heard[i].quality = q;
}

/* What the station hears of the transmission now. Without memory a new
 * listener has to wait for the next pass. */
static void list_put(radio_router *r, uint32_t ti, uint32_t slot, const result *res)
{
    tx *t = &r->tx[ti];
    station *s = &r->sta[slot];
    uint32_t i = list_find(t, slot), m, k;
    int is_new = i == NONE;
    router_listener *l;
    if (res->open == 0) {
        if (!is_new)
            list_del(r, ti, i);
        return;
    }
    if (is_new) {
        if (list_room(r, t, t->n + 1u) != 0)
            return;
        i = t->n;
        map_put(t, slot, i);
        t->n++;
        r->nlisten++;
        if (s->heard != NO_TX)
            r->tx[s->heard].x[list_find(&r->tx[s->heard], slot)].prev = (uint16_t)ti;
        t->x[i].next = s->heard;
        t->x[i].prev = NO_TX;
        s->heard = (uint16_t)ti;
        memset(&t->l[i], 0, sizeof t->l[i]);
        t->l[i].station = slot | (uint32_t)s->gen << SLOT_BITS;
        t->l[i].user = s->user;
        /* list_find(t, slot) works from here on */
    }
    l = &t->l[i];
    l->n = 0;
    for (m = res->open, k = 0; m != 0; m >>= 1, k++)
        if (m & 1u)
            heard_put(l, (uint8_t)k, res->q[k]);
    l->quality = l->heard[0].quality;
    l->coupled = res->direct == 0;
    t->x[i].open = res->open;
    t->x[i].direct = res->direct;
    t->x[i].stamp = t->stamp;
    if (is_new && r->change)
        r->change(r->change_ctx, t->num, l, 1);
}

/* ---- queues --------------------------------------------------------------------- */

static void q_out(radio_router *r, uint32_t ti)
{
    tx *t = &r->tx[ti];
    if (t->prev != NONE)
        r->tx[t->prev].next = t->next;
    else
        r->q[t->queue].head = t->next;
    if (t->next != NONE)
        r->tx[t->next].prev = t->prev;
    else
        r->q[t->queue].tail = t->prev;
}

static void q_in(radio_router *r, uint32_t ti, uint8_t queue)
{
    tx *t = &r->tx[ti];
    t->queue = queue;
    t->next = NONE;
    t->prev = r->q[queue].tail;
    if (t->prev != NONE)
        r->tx[t->prev].next = ti;
    else
        r->q[queue].head = ti;
    r->q[queue].tail = ti;
}

/* Something about its legs or relays changed: another pass at the next tick,
 * after the one that is under way, which goes on: nobody can keep it from its
 * end. Nor can anybody have the passes of others run all the time: after
 * HURRY of them it has to wait for the refresh, each of which allows one more. */
static void restart(radio_router *r, uint32_t ti)
{
    tx *t = &r->tx[ti];
    if (t->phase != PASS_START) {
        t->again = 1;
    } else if (t->queue == Q_DUE && t->hurry < HURRY) {
        t->hurry++;
        q_out(r, ti);
        q_in(r, ti, Q_SOON);
    }
}

/* ---- legs ------------------------------------------------------------------------ */

/* The station's radio, or one more of them, sends the transmission. */
static int leg_add(radio_router *r, uint32_t ti, uint32_t slot, const radio *a, uint8_t q)
{
    tx *t = &r->tx[ti];
    uint32_t ci, i;
    leg *g;
    legref *f;
    for (i = 0; i < t->nleg; i++) {
        g = &t->leg[i];
        if (g->sta == slot && g->khz == a->khz && g->q == q && (g->sites == 0) == (a->sites == 0)) {
            g->mask |= 1u << a->index;
            g->sites |= a->sites; /* nobody has asked for its ball yet */
            return 0;
        }
    }
    ci = chan_get(r, a->khz);
    if (ci == NONE)
        return -1;
    f = grown(r, r->chan[ci].leg, &r->chan[ci].capleg, r->chan[ci].nleg + 1u, sizeof *f);
    if (f != NULL)
        r->chan[ci].leg = f;
    g = f == NULL ? NULL : grown(r, t->leg, &t->capleg, t->nleg + 1u, sizeof *g);
    if (g == NULL) {
        chan_gc(r, ci);
        return -1;
    }
    t->leg = g;
    g += t->nleg;
    memset(g, 0, sizeof *g);
    g->sta = slot;
    g->khz = a->khz;
    g->chan = ci;
    g->at = r->chan[ci].nleg;
    g->mask = 1u << a->index;
    g->sites = a->sites;
    g->q = q;
    f[g->at].tx = ti;
    f[g->at].leg = t->nleg;
    f[g->at].sta = slot;
    r->chan[ci].nleg++;
    t->nleg++;
    t->rev = ++r->rev;
    return 0;
}

static void leg_del(radio_router *r, uint32_t ti, uint32_t i)
{
    tx *t = &r->tx[ti];
    uint32_t ci = t->leg[i].chan, at = t->leg[i].at;
    chan *c = &r->chan[ci];
    c->leg[at] = c->leg[--c->nleg];
    if (at != c->nleg)
        r->tx[c->leg[at].tx].leg[c->leg[at].leg].at = at;
    t->leg[i] = t->leg[--t->nleg];
    if (i != t->nleg)
        r->chan[t->leg[i].chan].leg[t->leg[i].at].leg = i;
    t->rev = ++r->rev;
    chan_gc(r, ci);
}

/* The leg goes on without these radios. */
static void leg_less(radio_router *r, uint32_t ti, uint32_t i, uint32_t mask)
{
    leg *g = &r->tx[ti].leg[i];
    const station *s = &r->sta[g->sta];
    unsigned k;
    if ((g->mask & mask) == 0)
        return;
    g->mask &= ~mask;
    if (g->mask == 0) {
        leg_del(r, ti, i);
        return;
    }
    g->sites = 0;
    for (k = 0; k < s->nrad; k++)
        if (g->mask >> s->rad[k].index & 1u)
            g->sites |= s->rad[k].sites;
    g->rev = 0;
    r->tx[ti].rev = ++r->rev;
}

/* What radio_reach_cm has over the two horizons, at most, for a transmitter at
 * one of the table's heights and any receiver; in earth radii. */
static float bound_at(radio_router *r, uint32_t step, uint32_t ground, uint32_t alt)
{
    static const int32_t CM[BOUND_ALTS] = {1000, 3048, 9144, 30480, 91440, 182880, 304800, 609600, 1219200, 3048000};
    float *b = &r->bound[step][ground][alt];
    uint32_t hz = (uint32_t)(30e6 * pow(2.0, step / 8.0) + 0.5), i;
    radio_pos p;
    if (*b > 0.0f)
        return *b;
    memset(&p, 0, sizeof p);
    p.lat = 0x40000000u;
    p.alt_cm = CM[alt];
    p.ground = (uint8_t)ground;
    for (i = 0; i < 2u * BOUND_ALTS; i++) {
        int32_t cm = CM[i / 2u];
        float over = (float)radio_reach_cm(&p, cm, (int)(i & 1u), hz) / EARTH_CM - horizon(p.alt_cm) - horizon(cm);
        *b = fmaxf(*b, over);
    }
    *b = fmaxf(*b, 0.0f) + BOUND_MARGIN;
    return *b;
}

/* With any receiver's horizon added: no less than radio_reach_cm. ANYWHERE
 * where that has no bound (HF, space). */
static float bound_of(radio_router *r, uint32_t khz, int32_t alt_cm, int ground)
{
    static const int32_t UPTO[BOUND_ALTS - 1u] = {3048, 9144, 30480, 91440, 182880, 304800, 609600, 1219200, 3048000};
    uint32_t step, k = 0, g = ground != 0;
    if (khz < 30000u || alt_cm > TOP_CM)
        return ANYWHERE;
    step = (uint32_t)(8.0f * log2f((float)khz / 30000.0f));
    if (step > BOUND_STEPS - 2u)
        step = BOUND_STEPS - 2u;
    while (alt_cm > UPTO[k])
        k++;
    return horizon(alt_cm) + fmaxf(fmaxf(bound_at(r, step, g, k), bound_at(r, step, g, k + 1u)),
                                   fmaxf(bound_at(r, step + 1u, g, k), bound_at(r, step + 1u, g, k + 1u)));
}

/* Where a leg's transmitters are, and their bound. */
static int leg_ball(radio_router *r, leg *g, ball *b, float *reach)
{
    const station *s = &r->sta[g->sta];
    if (g->sites == 0) {
        if (!s->have)
            return -1;
        b->x = s->pos.x;
        b->y = s->pos.y;
        b->z = s->pos.z;
        b->rad = 0.0f;
        b->alt_cm = s->pos.p.alt_cm;
        *reach = bound_of(r, g->khz, b->alt_cm, s->pos.p.ground);
        return 0;
    }
    if (g->rev != s->rev) {
        ball_of(s, g->sites, &g->b);
        g->reach = g->b.rad < 0.0f ? 0.0f : bound_of(r, g->khz, g->b.alt_cm, 1);
        g->rev = s->rev;
    }
    *b = g->b;
    *reach = g->reach;
    return b->rad < 0.0f ? -1 : 0;
}

/* Whether a receiver may hear it, by the bound alone. */
static int in_reach(const ball *from, float reach, const ball *to)
{
    float x = from->x - to->x, y = from->y - to->y, z = from->z - to->z;
    float lim = reach + horizon(to->alt_cm) + from->rad + to->rad;
    return reach >= ANYWHERE || to->alt_cm > TOP_CM || x * x + y * y + z * z <= lim * lim;
}

/* Adds who may hear the leg to r->cand (from *n on), each station once. */
static void leg_scan(radio_router *r, const tx *t, leg *g, uint32_t *n, uint32_t *couplers)
{
    const chan *c = &r->chan[g->chan];
    uint32_t nb = (c->n + BLOCK - 1u) / BLOCK, k, i;
    uint32_t ref[(SCAN_BLOCKS + 1u) * BLOCK];
    float d2[(SCAN_BLOCKS + 1u) * BLOCK];
    float reach, scale;
    int once = t->nleg == 1u;
    ball b;
    if (nb == 0 || leg_ball(r, g, &b, &reach) != 0)
        return;
    reach += b.rad + DRIFT;
    scale = 256.0f / ((reach + 0.08f) * (reach + 0.08f)); /* FL500 */
    charge(r, c->n);
    for (k = 0; k < nb; k += SCAN_BLOCKS) {
        uint32_t m = scan(r, &c->b[k], nb - k < SCAN_BLOCKS ? nb - k : SCAN_BLOCKS, &b, reach, ref, d2);
        charge(r, (size_t)m * WORK_CANDIDATE);
        for (i = 0; i < m; i++) {
            uint32_t slot = ref[i] & SLOT_MASK;
            float ring = d2[i] * scale;
            if (slot == t->sta)
                continue;
            if (!once || !(ref[i] & REF_ALONE)) {
                if (r->mark[slot] == r->token)
                    continue;
                r->mark[slot] = r->token;
            }
            r->cand[*n] = ref[i];
            r->ring[*n] = ring < 255.0f ? (uint8_t)ring : 255u;
            *couplers += ref[i] >> 31;
            ++*n;
        }
    }
}

/* Tells what was seen in one go: mark[] of stations, seen of transmissions. */
static uint32_t token_next(radio_router *r)
{
    uint32_t i;
    if (++r->token == 0) {
        memset(r->mark, 0, r->capsta * sizeof *r->mark);
        for (i = 0; i < r->ntx; i++)
            r->tx[i].seen = 0;
        r->token = 1;
    }
    return r->token;
}

/* Candidates of the legs, to r->list. Nearest first (by the first leg that
 * has them) if there are more than the budget may be good for. */
static uint32_t candidates(radio_router *r, tx *t, int relays, uint32_t *couplers)
{
    uint32_t n = 0, i, at[257];
    *couplers = 0;
    (void)token_next(r);
    for (i = 0; i < t->nleg; i++)
        if (relays || t->leg[i].sta == t->sta)
            leg_scan(r, t, &t->leg[i], &n, couplers);
    r->list = r->cand;
    if (n <= r->left / cost(t->nleg ? t->leg[0].khz : 0u))
        return n; /* all of them now: the order is all the same */
    memset(at, 0, sizeof at);
    for (i = 0; i < n; i++)
        at[r->ring[i] + 1u]++;
    for (i = 0; i < 256u; i++)
        at[i + 1u] += at[i];
    for (i = 0; i < n; i++)
        r->sorted[at[r->ring[i]]++] = r->cand[i];
    r->list = r->sorted;
    return n;
}

/* ---- paths ----------------------------------------------------------------------- */

static const band *band_of(radio_router *r, uint32_t khz)
{
    band *f = &r->band[hash(khz, 6u)];
    if (f->khz == khz)
        return f;
    f->khz = khz;
    f->w[0] = f->w[1] = 1.0f;
    f->fixed = 1000.0f; /* the ionosphere: nothing is known of what is best */
    if (khz >= 30000u) {
        radio_band_of(&f->b, khz * 1000u);
        f->w[0] = (float)pow(10.0, f->b.base_db[0] / -10.0);
        f->w[1] = (float)pow(10.0, f->b.base_db[1] / -10.0);
        f->fixed = (float)(-20.0 * log10(RADIO_EARTH_M) - f->b.wave.spread_db) + TOP_MARGIN;
    }
    return f;
}

static double metres(int32_t alt_cm) { return alt_cm * 0.01 > RADIO_MAST_M ? alt_cm * 0.01 : RADIO_MAST_M; }

/* The noise that a receiver cannot be without: with no ground nearer than the sea. */
static float noise_of(const band *f, const radio_pos *p)
{
    unsigned g = p->ground != 0;
    if (f->khz < 30000u)
        return 1.0f;
    return (float)(f->b.noise_own[g] + radio_noise(&f->b, (int)g, metres(p->alt_cm)));
}

static void spots_add(spots *o, const place *l, float lim, float w)
{
    uint32_t i = o->n++;
    o->x[i] = l->x;
    o->y[i] = l->y;
    o->z[i] = l->z;
    o->lim[i] = l->p.alt_cm > TOP_CM ? ANYWHERE : lim;
    o->up[i] = (float)(metres(l->p.alt_cm) / RADIO_EARTH_M);
    o->w[i] = w;
    o->at[i] = l;
}

/* The rest of the last eight: too far away. */
static void spots_pad(spots *o)
{
    uint32_t i;
    for (i = o->n; i % BLOCK != 0; i++) {
        o->x[i] = o->y[i] = o->z[i] = o->up[i] = o->lim[i] = 0.0f;
        o->w[i] = 1e36f;
    }
}

/* The leg's places to r->from. Sites stay there for the next listener. */
static void from_add(radio_router *r, const leg *g, const band *f)
{
    const station *s = &r->sta[g->sta];
    uint64_t m = g->sites & all_sites(s);
    unsigned i;
    if (g->sites == 0) {
        if (r->from.n < r->from_n)
            r->from_rev = 0; /* it takes the place of the first of them */
        if (s->have)
            spots_add(&r->from, &s->pos, bound_of(r, g->khz, s->pos.p.alt_cm, s->pos.p.ground),
                      f->w[s->pos.p.ground != 0]);
        return;
    }
    if (r->from.n == 0 && r->from_rev == s->rev && r->from_khz == g->khz && r->from_sites == g->sites) {
        r->from.n = r->from_n;
        return;
    }
    r->from_rev = r->from.n == 0 ? s->rev : 0u;
    r->from_khz = g->khz;
    r->from_sites = g->sites;
    for (i = 0; m != 0; i++, m >>= 1)
        if (m & 1u)
            spots_add(&r->from, &s->site[i], bound_of(r, g->khz, s->site[i].p.alt_cm, 1), f->w[1]);
    r->from_n = r->from.n;
    charge(r, ROUTER_SITES * WORK_PAIR);
}

static void to_load(radio_router *r, const station *s, const radio *a, const band *f)
{
    uint64_t m = a->sites & all_sites(s);
    unsigned i;
    r->to.n = 0;
    if (a->sites == 0) {
        if (s->have)
            spots_add(&r->to, &s->pos, s->pos.h, noise_of(f, &s->pos.p));
    } else {
        float noise = s->nsite ? noise_of(f, &s->site[0].p) : 1.0f; /* the same at all of them */
        for (i = 0; m != 0; i++, m >>= 1)
            if (m & 1u)
                spots_add(&r->to, &s->site[i], s->site[i].h, noise);
    }
}

static float least_of(const float *k, uint32_t n)
{
    float m[BLOCK] = {NO_KEY, NO_KEY, NO_KEY, NO_KEY, NO_KEY, NO_KEY, NO_KEY, NO_KEY};
    uint32_t i, j;
    for (i = 0; i < n; i += BLOCK)
        for (j = 0; j < BLOCK; j++)
            m[j] = k[i + j] < m[j] ? k[i + j] : m[j];
    for (j = 1; j < BLOCK; j++)
        m[0] = m[j] < m[0] ? m[j] : m[0];
    return m[0];
}

/* The key of every pair of r->from and r->to: the square of the distance by
 * the factors of both ends, that is, how weak the signal is at the best.
 * NO_KEY where the bound says that nothing is heard, and for those that p has
 * been through. */
static void pairs_load(radio_router *r, const part *p)
{
    const spots *a = &r->from, *b = &r->to;
    uint32_t i, j, m, ties = p->done ? p->ties : 0u;
    float last = p->done ? p->key : 0.0f;
    r->turned = a->n > b->n;
    if (r->turned) {
        a = &r->to;
        b = &r->from;
    }
    spots_pad(r->turned ? &r->from : &r->to);
    for (i = 0; i < a->n; i++) {
        float *k = r->key[i];
        for (j = 0; j < b->n; j += BLOCK)
            for (m = 0; m < BLOCK; m++) {
                float x = a->x[i] - b->x[j + m], y = a->y[i] - b->y[j + m], z = a->z[i] - b->z[j + m];
                float d2 = x * x + y * y + z * z, lim = a->lim[i] + b->lim[j + m], up = a->up[i] - b->up[j + m];
                float slant2 = (1.0f + a->up[i]) * (1.0f + b->up[j + m]) * d2 + up * up;
                float v = (slant2 > 2.5e-12f ? slant2 : 2.5e-12f) * a->w[i] * b->w[j + m]; /* 10 m, as in far.c */
                v = d2 <= lim * lim ? v : NO_KEY;
                k[j + m] = v < last ? NO_KEY : v;
            }
        for (j = 0; j < b->n && ties; j++)
            if (k[j] == last) {
                k[j] = NO_KEY;
                ties--;
            }
        r->least[i] = least_of(k, b->n);
    }
    r->nkey = b->n;
    charge(r, (size_t)a->n * (b->n + BLOCK) * WORK_PAIR);
}

/* The most promising pair that is left, once. */
static int pairs_next(radio_router *r, const radio_pos **from, const radio_pos **to, float *key)
{
    uint32_t n = r->turned ? r->to.n : r->from.n, i, row = 0, col = 0;
    const place *a, *b;
    for (i = 1; i < n; i++)
        if (r->least[i] < r->least[row])
            row = i;
    if (n == 0 || !(r->least[row] < NO_KEY))
        return -1;
    while (r->key[row][col] > r->least[row])
        col++;
    *key = r->least[row];
    r->key[row][col] = NO_KEY;
    r->least[row] = r->nkey > 1u ? least_of(r->key[row], r->nkey) : NO_KEY;
    a = (r->turned ? &r->to : &r->from)->at[row];
    b = (r->turned ? &r->from : &r->to)->at[col];
    *from = r->turned ? &b->p : &a->p;
    *to = r->turned ? &a->p : &b->p;
    return 0;
}

/* The best signal from r->from to r->to, in p->snr; far below everything if
 * nobody could hear it. Tries the most promising pair first, until no other
 * can be better in free space than the best so far is on its real path, or
 * that is clean. A relay goes out with quality sent: it is not tried where
 * it could not beat the quality have. -1: the budget is spent; the next call
 * goes on from there. */
static int best_pair(radio_router *r, part *p, const band *f, uint8_t sent, uint8_t have)
{
    uint32_t most = p->paths < STATION_PATHS ? PAIR_PATHS : FEW_PATHS, c = cost(f->khz);
    const radio_pos *from, *to;
    float key;
    if (r->left == 0 || r->work <= 0)
        return -1;
    if (p->done == 0)
        p->snr = -1000.0f;
    pairs_load(r, p);
    while (p->done < r->from.n * r->to.n && p->snr < RADIO_SNR_CLEAN && pairs_next(r, &from, &to, &key) == 0) {
        float top = f->fixed - 10.0f * log10f(key);
        radio_link k;
        if (top <= p->snr || top < RADIO_SNR_EDGE - RADIO_SNR_HYST)
            break;
        if (sent && p->done == 0 && radio_quality_relay(sent, radio_quality(top, 1)) <= have)
            break;
        if (p->done >= most && r->extra < c)
            break;
        if (r->left == 0)
            return -1;
        r->extra -= p->done >= most ? c : 0u;
        spend(r, f->khz);
        r->paths++;
        radio_path(r->t, r->have_env ? &r->env : NULL, from, to, f->khz * 1000u, &k);
        p->ties = p->done && key == p->key ? p->ties + 1u : 1u;
        p->key = key;
        p->done++;
        if (k.snr_db > p->snr)
            p->snr = k.snr_db;
    }
    p->paths += p->done * c;
    p->done = 0;
    return 0;
}

/* The listener's radios, those that hear the same together. */
static uint32_t groups_of(radio_router *r, const station *s)
{
    uint32_t n = 0, i, k;
    for (i = 0; i < s->nrad; i++) {
        const radio *a = &s->rad[i];
        if (!hears(a) || (s->tx_mask >> a->index & 1u))
            continue;
        for (k = 0; k < n && (r->group[k].khz != a->khz || r->group[k].a->sites != a->sites); k++) {
        }
        if (k == n) {
            r->group[n].khz = a->khz;
            r->group[n].mask = 0;
            r->group[n++].a = a;
        }
        r->group[k].mask |= 1u << a->index;
    }
    return n;
}

/* The radios of the mask hear a signal; was: those that heard it until now. */
static void hear(result *o, uint32_t mask, uint32_t was, float snr, uint8_t sent)
{
    uint8_t q[2];
    uint32_t i;
    for (i = 0; i < 2u; i++) {
        q[i] = radio_quality(snr, (int)i);
        if (sent && q[i]) {
            q[i] = radio_quality_relay(sent, q[i]);
            q[i] = q[i] < RADIO_Q_EDGE ? (uint8_t)RADIO_Q_EDGE : q[i]; /* both squelches are open: it is heard, badly */
        }
    }
    for (i = 0; i < ROUTER_RADIOS; i++) {
        uint8_t v = q[was >> i & 1u];
        if (!(mask >> i & 1u) || v == 0)
            continue;
        o->open |= 1u << i;
        if (!sent)
            o->direct |= 1u << i;
        if (v > o->q[i])
            o->q[i] = v;
    }
}

/* What a station hears of a transmission, in p->res: every radio, every way.
 * known: how the talker's own legs reach it, from this pass. -1: the budget
 * is spent, and the next call with the same p goes on. */
static int look(radio_router *r, uint32_t ti, uint32_t slot, const relay *known, int direct_only, part *p)
{
    tx *t = &r->tx[ti];
    station *s = &r->sta[slot];
    uint32_t was = list_find(t, slot), open = 0, direct = 0, from_rev = r->sta[t->sta].rev, n, k, i;
    uint32_t stages = direct_only ? 1u : t->nleg + 1u; /* the talker's own legs together, then each leg */
    if (p->slot != slot || p->rev != s->rev || p->from_rev != from_rev || p->legs != t->rev) {
        memset(p, 0, sizeof *p);
        p->slot = slot;
        p->rev = s->rev;
        p->from_rev = from_rev;
        p->legs = t->rev;
        r->candidates++;
    }
    if (was != NONE) {
        open = t->x[was].open;
        direct = t->x[was].direct;
    }
    if (s->moving)
        pos_fresh(r, s, 0);
    n = slot == t->sta ? 0u : groups_of(r, s);
    charge(r, WORK_STATION + (size_t)s->nrad * n + (size_t)stages * n * 16u);
    for (; p->group < n; p->group++, p->stage = 0) {
        const group *a = &r->group[p->group];
        const band *f = NULL;
        ball b, c;
        if (ball_get(s, a->a, &b) != 0)
            continue;
        for (; p->stage < stages; p->stage++) {
            float reach;
            uint8_t sent = 0, have = 0;
            if (p->stage == 0 && known) {
                for (i = 0; i < ROUTER_RADIOS; i++)
                    if ((a->mask >> i & 1u) && known->q[i]) {
                        p->res.q[i] = known->q[i];
                        p->res.open |= 1u << i;
                        p->res.direct |= 1u << i;
                    }
                continue;
            }
            r->from.n = 0;
            if (p->stage == 0) {
                for (k = 0; k < t->nleg; k++) {
                    leg *g = &t->leg[k];
                    if (g->khz == a->khz && g->sta == t->sta && leg_ball(r, g, &c, &reach) == 0 && in_reach(&c, reach, &b))
                        from_add(r, g, f = band_of(r, a->khz));
                }
            } else {
                leg *g = &t->leg[p->stage - 1u];
                if (g->khz != a->khz || g->sta == t->sta || g->sta == slot)
                    continue;
                have = 255;
                for (i = 0; i < ROUTER_RADIOS; i++)
                    if ((a->mask >> i & 1u) && p->res.q[i] < have)
                        have = p->res.q[i];
                sent = g->q;
                /* noise only adds: never better than what goes out */
                if (sent > have && leg_ball(r, g, &c, &reach) == 0 && in_reach(&c, reach, &b))
                    from_add(r, g, f = band_of(r, a->khz));
            }
            if (r->from.n == 0)
                continue;
            to_load(r, s, a->a, f);
            if (best_pair(r, p, f, sent, have) != 0)
                return -1;
            hear(&p->res, a->mask, sent ? open : direct, p->snr, sent);
        }
    }
    p->slot = NONE;
    return 0;
}

/* ---- relays ------------------------------------------------------------------------- */

/* Whether leg_add makes one leg of two radios of a relay. */
static int same_leg(const relay *o, const radio *a, const radio *b)
{
    return a->khz == b->khz && (a->sites == 0) == (b->sites == 0) && o->out[a->index] == o->out[b->index];
}

/* A coupling station that hears the talker: what goes out on its radios. */
static void relay_of(const station *s, uint32_t slot, const result *res, relay *o)
{
    unsigned a, b;
    memset(o, 0, sizeof *o);
    o->slot = slot;
    o->rev = s->rev;
    memcpy(o->q, res->q, sizeof o->q);
    for (b = 0; b < s->nrad; b++) {
        const radio *in = &s->rad[b];
        uint8_t q = res->q[in->index];
        if (q == 0 || !(s->couples >> in->index & 1u))
            continue;
        for (a = 0; a < s->nrad; a++) {
            const radio *out = &s->rad[a];
            if ((out->flags & ROUTER_TX) && out->group == in->group && out->khz && out->khz != in->khz &&
                q > o->out[out->index])
                o->out[out->index] = q;
        }
    }
    for (a = 0; a < s->nrad; a++) {
        const radio *x = &s->rad[a];
        for (b = 0; b < a && !same_leg(o, x, &s->rad[b]); b++) {
        }
        if (o->out[x->index] && b == a)
            o->legs |= 1u << x->index;
    }
}

/* The legs of the relays. Where there are too many the best go. One that
 * finds no memory is left out until the next pass. */
static void relays_build(radio_router *r, uint32_t ti)
{
    tx *t = &r->tx[ti];
    struct { uint32_t rel, radio; } best[RELAY_LEGS];
    uint32_t at[256] = {0}, i, a, b, n = 0, scan = 0, own;
    int pass;
    for (i = t->nleg; i-- > 0;)
        if (t->leg[i].sta != t->sta)
            leg_del(r, ti, i);
    own = t->nleg;
    charge(r, (size_t)t->nrel * ROUTER_RADIOS * 2u);
    for (pass = 0; pass < 2; pass++) { /* how many have each quality; then, the best first, which */
        for (i = 0; i < t->nrel; i++) {
            const relay *y = &t->rel[i];
            const station *s = &r->sta[y->slot];
            if (y->legs == 0)
                continue;
            if (y->rev != s->rev) { /* no longer what it was */
                t->again = 1;
                continue;
            }
            for (a = 0; a < s->nrad; a++) {
                uint32_t *k = &at[y->out[s->rad[a].index]];
                if (!(y->legs >> s->rad[a].index & 1u))
                    continue;
                if (pass && *k < RELAY_LEGS) {
                    best[*k].rel = i;
                    best[*k].radio = a;
                }
                ++*k;
            }
        }
        for (i = 256; i-- > 0 && pass == 0;) {
            a = at[i];
            at[i] = n;
            n += a;
        }
    }
    for (i = 0; i < n && i < RELAY_LEGS; i++) {
        const relay *y = &t->rel[best[i].rel];
        const station *s = &r->sta[y->slot];
        const radio *x = &s->rad[best[i].radio];
        uint32_t ci = chan_find(r, x->khz);
        scan += ci == NONE ? 0u : r->chan[ci].n;
        if (scan > RELAY_SCAN && t->nleg > own) {
            scan -= r->chan[ci].n;
            continue;
        }
        for (b = best[i].radio; b < s->nrad; b++)
            if (same_leg(y, x, &s->rad[b]) && y->out[x->index])
                (void)leg_add(r, ti, y->slot, &s->rad[b], y->out[x->index]);
    }
    charge(r, (size_t)(n < RELAY_LEGS ? n : RELAY_LEGS) * ROUTER_RADIOS * 2u);
}

/* The station's coupling, as it was, is over: its legs go, and what it took
 * part in has another pass. What a pass that is under way knows of it is
 * known to be old by its rev. */
static void relay_gone(radio_router *r, uint32_t slot)
{
    const station *s = &r->sta[slot];
    uint32_t done[ROUTER_RADIOS], n = 0, i, k, ci;
    for (i = 0; i < s->nrad; i++) {
        const radio *a = &s->rad[i];
        if (!(a->flags & ROUTER_TX) || a->group == 0 || a->khz == 0)
            continue;
        for (k = 0; k < n && done[k] != a->khz; k++) {
        }
        if (k < n)
            continue;
        done[n++] = a->khz;
        if ((ci = chan_find(r, a->khz)) == NONE)
            continue;
        charge(r, r->chan[ci].nleg);
        for (k = r->chan[ci].nleg; k-- > 0;) {
            legref f = r->chan[ci].leg[k];
            if (f.sta != slot || r->tx[f.tx].sta == slot)
                continue;
            leg_del(r, f.tx, f.leg);
            restart(r, f.tx);
        }
    }
}

/* ---- a pass --------------------------------------------------------------------------- */

static void batch_flush(radio_router *r, uint32_t ti)
{
    tx *t = &r->tx[ti];
    uint32_t n = r->batch.n, i;
    if (n == 0)
        return;
    r->batch.n = 0;
    radio_path_many(r->t, r->have_env ? &r->env : NULL, &r->one->p, r->khz * 1000u, r->batch.rx, n, r->batch.out);
    r->paths += n;
    for (i = 0; i < n; i++) {
        uint32_t slot = r->batch.slot[i], was = list_find(t, slot), bit = 1u << r->batch.index[i];
        result res;
        uint8_t q = radio_quality(r->batch.out[i].snr_db, was != NONE && (t->x[was].direct & bit));
        if (was != NONE && q && t->x[was].open == bit && t->x[was].direct == bit) { /* as before */
            t->l[was].quality = t->l[was].heard[0].quality = q;
            t->x[was].stamp = t->stamp;
            continue;
        }
        res.open = res.direct = q ? bit : 0u;
        res.q[r->batch.index[i]] = q;
        list_put(r, ti, slot, &res);
    }
}

/* Takes a station's receiver into the batch, if it is in reach. One place on
 * either side and one way to hear it, as with nearly all aircraft. */
static void quick(radio_router *r, uint32_t ti, uint32_t slot, uint32_t index)
{
    station *s = &r->sta[slot];
    float lim;
    pos_fresh(r, s, 0);
    r->candidates++;
    charge(r, WORK_QUICK);
    if (!s->have || (s->tx_mask >> index & 1u))
        return;
    lim = r->reach + s->pos.h;
    if (r->reach < ANYWHERE && s->pos.p.alt_cm <= TOP_CM && dist2(r->one, &s->pos) > lim * lim)
        return;
    spend(r, r->khz);
    r->batch.slot[r->batch.n] = slot;
    r->batch.index[r->batch.n] = (uint8_t)index;
    r->batch.rx[r->batch.n] = s->pos.p;
    if (++r->batch.n == BATCH)
        batch_flush(r, ti);
}

/* The place of a leg that has just one, or NULL. */
static const place *only_place(const station *s, uint64_t sites)
{
    uint64_t m = sites & all_sites(s);
    unsigned i = 0;
    if (sites == 0)
        return s->have ? &s->pos : NULL;
    if (m == 0 || (m & (m - 1u)) != 0)
        return NULL;
    while (!(m >> i & 1u))
        i++;
    return &s->site[i];
}

static void work_free(radio_router *r, tx *t)
{
    mem(r, t->work, t->capwork * sizeof *t->work, 0);
    t->work = NULL;
    t->nwork = t->capwork = t->work_at = 0;
}

/* Keeps what is left of a pass. Without memory for it the pass ends here. */
static int pause(radio_router *r, tx *t, int saved, uint32_t at, uint32_t n)
{
    uint32_t i, *w;
    if (saved) {
        t->work_at = at;
        return 0;
    }
    work_free(r, t);
    w = grown(r, t->work, &t->capwork, n - at, sizeof *w);
    if (w == NULL) {
        t->phase = PASS_START;
        return 1;
    }
    charge(r, n - at);
    t->work = w;
    for (i = at; i < n; i++)
        w[i - at] = r->list[i] & SLOT_MASK;
    t->nwork = n - at;
    return 0;
}

/* Goes on with the transmission's pass. 1: it ended, 0: the budget did. */
static int pass(radio_router *r, uint32_t ti)
{
    tx *t = &r->tx[ti];
    uint32_t n = t->nwork, i = t->work_at, couplers = 0;
    int saved = 1;
    legs_fresh(r, t);
    if (t->phase == PASS_START) {
        work_free(r, t);
        charge(r, WORK_PASS);
        t->part.slot = NONE;
        t->again = 0;
        t->nrel = 0;
        saved = 0;
        i = 0;
        n = candidates(r, t, 0, &couplers);
        if (couplers) {
            uint32_t k, m = 0;
            for (k = 0; k < n; k++)
                if (r->list[k] & REF_COUPLER)
                    r->sorted[m++] = r->list[k]; /* from cand, or from further on */
            r->list = r->sorted;
            n = m;
            t->phase = PASS_COUPLERS;
        } else {
            relays_build(r, ti); /* none */
            t->stamp++;
            t->phase = PASS_ALL;
            (void)list_room(r, t, n); /* or as they come */
            charge(r, (size_t)n * 4u);
        }
    }
    if (t->phase == PASS_COUPLERS) {
        for (; i < n; i++) {
            uint32_t slot = (saved ? t->work[i] : r->list[i]) & SLOT_MASK;
            relay *a;
            if (r->left == 0 || r->work <= 0 || look(r, ti, slot, NULL, 1, &t->part) != 0)
                return pause(r, t, saved, i, n);
            a = grown(r, t->rel, &t->caprel, t->nrel + 1u, sizeof *a);
            if (a == NULL)
                continue; /* couples nothing this time */
            t->rel = a;
            relay_of(&r->sta[slot], slot, &t->part.res, &a[t->nrel++]);
            charge(r, ROUTER_RADIOS * ROUTER_RADIOS);
        }
        relays_build(r, ti);
        work_free(r, t);
        saved = 0;
        i = 0;
        t->stamp++;
        t->phase = PASS_ALL;
        n = candidates(r, t, 1, &couplers);
        (void)list_room(r, t, n);
        charge(r, (size_t)n * 4u);
    }
    if (t->phase == PASS_ALL) {
        int simple = t->nleg == 1u && (r->one = only_place(&r->sta[t->sta], t->leg[0].sites)) != NULL;
        if (simple) {
            r->khz = t->leg[0].khz;
            r->reach = bound_of(r, r->khz, r->one->p.alt_cm, r->one->p.ground);
        }
        for (; i < n; i++) {
            uint32_t ref = saved ? t->work[i] : r->list[i], slot = ref & SLOT_MASK, k;
            const station *s = &r->sta[slot];
            const relay *known = NULL;
            if (r->left == 0 || r->work <= 0)
                break;
            if (i + AHEAD < n)
                PREFETCH(&r->sta[(saved ? t->work[i + AHEAD] : r->list[i + AHEAD]) & SLOT_MASK].pos);
            if (simple && saved && !s->couples) /* it waited, and its radios may be others now */
                ref |= alone(s, r->khz);
            if (simple && (ref & (REF_ALONE | REF_COUPLER)) == REF_ALONE) {
                quick(r, ti, slot, (ref >> REF_INDEX_SHIFT) & 31u);
                continue;
            }
            for (k = 0; s->couples && k < t->nrel; k++)
                if (t->rel[k].slot == slot && t->rel[k].rev == s->rev)
                    known = &t->rel[k];
            charge(r, k);
            if (look(r, ti, slot, known, 0, &t->part) != 0)
                break;
            list_put(r, ti, slot, &t->part.res);
        }
        batch_flush(r, ti);
        if (i < n)
            return pause(r, t, saved, i, n);
        work_free(r, t);
        t->nrel = 0;
        t->phase = PASS_END;
        t->work_at = t->n;
        charge(r, t->n);
    }
    /* Whoever was not found leaves: all below work_at have still to be asked.
     * If others left meanwhile, the last took their places, and was before. */
    for (i = t->work_at < t->n ? t->work_at : t->n; i-- > 0;)
        if (t->x[i].stamp != t->stamp) {
            if (r->work <= 0) {
                t->work_at = i + 1u;
                return 0;
            }
            charge(r, WORK_DELETE);
            list_del(r, ti, i);
        }
    t->work_at = 0;
    t->phase = PASS_START;
    r->refreshes++;
    return 1;
}

/* One transmission as far as the budget and its turn go. */
static void serve(radio_router *r, uint32_t ti)
{
    tx *t = &r->tx[ti];
    size_t all = r->left, mine = all < (size_t)t->turn ? all : (size_t)t->turn, n;
    int64_t work = r->work, my_work = (int64_t)t->turn * r->per_path;
    int done;
    r->left = mine;
    r->work = my_work = work < my_work ? work : my_work;
    done = pass(r, ti);
    n = mine - r->left;
    r->left = all - n;
    my_work -= r->work;
    r->work = work - my_work;
    if (done) {
        uint8_t again = t->again, late = t->queue == Q_DUE || t->queue == Q_LONG;
        t->turn = TURN;
        t->whole = 1;
        t->again = 0;
        if (late && t->hurry)
            t->hurry--;
        q_out(r, ti);
        q_in(r, ti, Q_DUE);
        t->due = r->now + ROUTER_REFRESH_MS;
        if (again)
            restart(r, ti);
        return;
    }
    if ((int64_t)n < my_work / r->per_path)
        n = (size_t)(my_work / r->per_path);
    t->turn = n < (size_t)t->turn ? t->turn - (int32_t)n : 0;
    if (t->turn == 0) {
        t->turn = TURN;
        q_out(r, ti);
        q_in(r, ti, Q_LONG);
    }
}

/* A station's radios of the mask have something new to hear, or it is
 * somewhere else: looks at all that goes on on their channels. The one where
 * the budget ends has a pass at the next tick; what is left then comes with
 * the refreshes. */
static void at_once(radio_router *r, uint32_t slot, uint32_t mask)
{
    station *s = &r->sta[slot];
    uint32_t token = token_next(r), k, i, m;
    if (!borrow(r, ROUTER_TUNE_PATHS))
        return;
    for (m = 0; m < s->nrad; m++) {
        const uint32_t ci = s->rad[m].chan;
        ball b, g;
        if (ci == NONE || !(mask >> s->rad[m].index & 1u))
            continue;
        /* All radios on the channel together, when it is the first one's turn. */
        b.rad = -1.0f;
        for (i = 0; i < s->nrad; i++) {
            if (s->rad[i].chan != ci || !(mask >> s->rad[i].index & 1u))
                continue;
            if (i < m)
                break;
            if (ball_get(s, &s->rad[i], &g) != 0)
                continue;
            if (b.rad < 0.0f)
                b = g;
            else
                ball_join(&b, &g);
        }
        if (i < m)
            continue;
        for (k = 0; k < r->chan[ci].nleg && r->work > 0; k++) {
            uint32_t ti = r->chan[ci].leg[k].tx;
            tx *t = &r->tx[ti];
            leg *f = &t->leg[r->chan[ci].leg[k].leg];
            float reach;
            part p;
            charge(r, WORK_LEG);
            if (t->seen == token || t->sta == slot || f->sta == slot)
                continue;
            if (list_find(t, slot) == NONE &&
                (b.rad < 0.0f || leg_ball(r, f, &g, &reach) != 0 || !in_reach(&g, reach + DRIFT, &b)))
                continue;
            t->seen = token;
            legs_fresh(r, t);
            charge(r, t->nleg);
            p.slot = NONE;
            if (r->left == 0 || look(r, ti, slot, NULL, 0, &p) != 0) {
                restart(r, ti);
                repay(r);
                return;
            }
            list_put(r, ti, slot, &p.res);
            if (s->couples) {
                int takes_part = (p.res.direct & s->couples) != 0;
                for (i = 0; i < t->nleg && !takes_part; i++)
                    takes_part = t->leg[i].sta == slot;
                if (takes_part)
                    restart(r, ti);
            }
        }
    }
    repay(r);
}

/* The radios of the mask hear nothing any more. */
static void silence(radio_router *r, uint32_t slot, uint32_t mask)
{
    uint32_t ti = r->sta[slot].heard;
    while (ti != NO_TX) {
        tx *t = &r->tx[ti];
        uint32_t i = list_find(t, slot), next = t->x[i].next, was = t->x[i].open, k, j;
        router_listener *l = &t->l[i];
        if (was & mask) {
            for (k = j = 0; k < l->n; k++)
                if (!(mask >> l->heard[k].radio & 1u))
                    l->heard[j++] = l->heard[k];
            for (k = j; k < ROUTER_HEARD; k++)
                l->heard[k].radio = l->heard[k].quality = 0;
            l->n = (uint8_t)j;
            t->x[i].open &= ~mask;
            t->x[i].direct &= ~mask;
            if (t->x[i].open != 0) /* more radios than are listed: which, the pass finds */
                for (k = 0, j = t->x[i].open; j != 0; j &= j - 1u)
                    k++;
            else
                k = 0;
            if (k != l->n)
                restart(r, ti);
            if (l->n == 0) {
                list_del(r, ti, i);
            } else {
                l->quality = l->heard[0].quality;
                l->coupled = t->x[i].direct == 0;
            }
        }
        ti = next;
    }
}

/* ---- the interface ---------------------------------------------------------------- */

radio_router *router_new(const terrain *t, router_pos_fn pos, void *ctx)
{
    radio_router *r = calloc(1, sizeof *r);
    unsigned i;
    if (r == NULL)
        return NULL;
    router_set_terrain(r, t);
    r->pos = pos;
    r->pos_ctx = ctx;
    r->alloc = std_realloc;
    r->memory = sizeof *r;
    r->free_head = r->free_tail = NONE;
    r->chan_free = r->tx_free = NONE;
    r->spare = ROUTER_SPARE_PATHS;
    r->extra = EXTRA_MOST;
    for (i = 0; i < Q_COUNT; i++)
        r->q[i].head = r->q[i].tail = NONE;
    memset(r->by_num, 0xff, sizeof r->by_num);
    return r;
}

static size_t scratch_bytes(uint32_t cap) { return cap * (3u * sizeof(uint32_t) + 1u); }

void router_free(radio_router *r)
{
    uint32_t i;
    if (r == NULL)
        return;
    for (i = 0; i < r->ntx; i++) {
        tx *t = &r->tx[i];
        mem(r, t->leg, 0, 0);
        mem(r, t->l, 0, 0);
        mem(r, t->rel, 0, 0);
        mem(r, t->work, 0, 0);
    }
    for (i = 0; i < r->nchan; i++) {
        mem(r, r->chan[i].b, 0, 0);
        mem(r, r->chan[i].leg, 0, 0);
    }
    for (i = 0; i < r->nsta; i++) {
        mem(r, r->sta[i].rad, 0, 0);
        mem(r, r->sta[i].site, 0, 0);
    }
    mem(r, r->tx, 0, 0);
    mem(r, r->chan, 0, 0);
    mem(r, r->map, 0, 0);
    mem(r, r->sta, 0, 0);
    mem(r, r->mark, 0, 0);
    free(r);
}

void router_set_terrain(radio_router *r, const terrain *t)
{
    r->t = t;
    r->per_path = t ? WORK_TERRAIN : WORK_SMOOTH;
}

void router_set_env(radio_router *r, const radio_env *env)
{
    r->have_env = env != NULL;
    if (env)
        r->env = *env;
}

void router_on_change(radio_router *r, router_change_fn fn, void *ctx)
{
    r->change = fn;
    r->change_ctx = ctx;
}

void router_set_realloc(radio_router *r, router_realloc_fn fn, void *ctx)
{
    r->alloc = fn ? fn : std_realloc;
    r->alloc_ctx = ctx;
}

void router_set_scalar(radio_router *r, int on) { r->scalar = on; }

uint32_t router_channel(uint32_t freq_khz)
{
    if (freq_khz < 117975u || freq_khz >= 137000u)
        return freq_khz;
    switch (freq_khz % 100u) {
    case 5: /* the 8.33 kHz raster's name for a 25 kHz channel */
    case 55:
    case 30:
    case 80:
        return freq_khz - 5u;
    case 20: /* two decimals */
    case 70:
        return freq_khz + 5u;
    default:
        return freq_khz;
    }
}

static station *station_get(const radio_router *r, uint32_t number)
{
    uint32_t slot = number & SLOT_MASK;
    if (slot >= r->nsta || !r->sta[slot].used || r->sta[slot].gen != number >> SLOT_BITS)
        return NULL;
    return &r->sta[slot];
}

static int stations_grow(radio_router *r)
{
    uint32_t cap = r->capsta ? r->capsta * 2u : 64u;
    uint32_t *scratch;
    station *s;
    if (r->nsta < r->capsta)
        return 0;
    if (cap > MAX_STATIONS)
        cap = MAX_STATIONS;
    if (r->nsta >= cap)
        return -1;
    scratch = mem(r, NULL, 0, scratch_bytes(cap));
    if (scratch == NULL)
        return -1;
    s = mem(r, r->sta, r->capsta * sizeof *s, cap * sizeof *s);
    if (s == NULL) {
        mem(r, scratch, scratch_bytes(cap), 0);
        return -1;
    }
    r->sta = s;
    mem(r, r->mark, scratch_bytes(r->capsta), 0);
    memset(scratch, 0, cap * sizeof *scratch); /* no mark is of a token that is in use */
    r->mark = scratch;
    r->cand = scratch + cap;
    r->sorted = r->cand + cap;
    r->ring = (uint8_t *)(r->sorted + cap);
    r->capsta = cap;
    return 0;
}

uint32_t router_station(radio_router *r, void *user)
{
    uint32_t slot;
    uint16_t gen = 1;
    station *s;
    if (r->nfree <= REUSE_AFTER && stations_grow(r) == 0) {
        slot = r->nsta++;
    } else if (r->nfree) {
        slot = r->free_head;
        r->free_head = r->sta[slot].next;
        if (r->free_head == NONE)
            r->free_tail = NONE;
        r->nfree--;
        gen = r->sta[slot].gen;
    } else {
        return NONE;
    }
    s = &r->sta[slot];
    memset(s, 0, sizeof *s);
    s->user = user;
    s->gen = gen;
    s->used = 1;
    s->rev = ++r->rev;
    s->tx = s->heard = NO_TX;
    r->nlive++;
    return slot | (uint32_t)gen << SLOT_BITS;
}

static void tx_close(radio_router *r, uint32_t ti)
{
    tx *t = &r->tx[ti];
    uint32_t i;
    list_end(r, ti);
    for (i = t->nleg; i-- > 0;)
        leg_del(r, ti, i);
    q_out(r, ti);
    r->by_num[t->num] = NO_TX;
    r->sta[t->sta].tx = NO_TX;
    r->sta[t->sta].tx_mask = 0;
    r->sta[t->sta].rev = ++r->rev;
    work_free(r, t);
    if (t->cap > 256u) { /* small lists wait for the next one */
        mem(r, t->l, list_bytes(t->cap, t->map_bits), 0);
        t->l = NULL;
        t->x = NULL;
        t->map = NULL;
        t->cap = t->map_bits = 0;
    }
    t->used = 0;
    t->nrel = 0;
    t->next = r->tx_free;
    r->tx_free = ti;
    r->tx_live--;
}

void router_drop(radio_router *r, uint32_t number)
{
    station *s = station_get(r, number);
    uint32_t slot = number & SLOT_MASK;
    unsigned i;
    if (s == NULL)
        return;
    if (s->tx != NO_TX)
        tx_close(r, s->tx);
    if (s->couples)
        relay_gone(r, slot);
    silence(r, slot, UINT32_MAX);
    for (i = 0; i < s->nrad; i++)
        if (s->rad[i].chan != NONE)
            entry_del(r, &s->rad[i]);
    r->nradios -= s->nrad;
    mem(r, s->rad, s->nrad * sizeof *s->rad, 0);
    mem(r, s->site, s->nsite * sizeof *s->site, 0);
    s->rad = NULL;
    s->site = NULL;
    s->nrad = s->nsite = 0;
    s->used = 0;
    s->rev = ++r->rev;
    s->couples = 0;
    s->moving = 0;
    s->user = NULL;
    s->gen = (uint16_t)(s->gen >= 4095u ? 1u : s->gen + 1u);
    s->next = NONE;
    if (r->free_tail != NONE)
        r->sta[r->free_tail].next = slot;
    else
        r->free_head = slot;
    r->free_tail = slot;
    r->nfree++;
    r->nlive--;
}

int router_set_sites(radio_router *r, uint32_t number, const radio_pos *site, size_t n)
{
    station *s = station_get(r, number);
    uint32_t slot = number & SLOT_MASK, mask = 0;
    place *l = NULL;
    size_t i;
    if (s == NULL || n > ROUTER_SITES)
        return -1;
    for (i = 0; i < n && n == s->nsite; i++)
        if (site[i].lat != s->site[i].p.lat || site[i].lon != s->site[i].p.lon ||
            site[i].alt_cm != s->site[i].p.alt_cm)
            break;
    if (i == n && n == s->nsite)
        return 0;
    if (n) {
        l = mem(r, NULL, 0, n * sizeof *l);
        if (l == NULL)
            return -1;
    }
    for (i = 0; i < n; i++) {
        radio_pos p = site[i];
        p.ground = 1;
        place_set(&l[i], &p);
    }
    mem(r, s->site, s->nsite * sizeof *s->site, 0);
    s->site = l;
    s->nsite = (uint8_t)n;
    s->rev = ++r->rev;
    balls_of(s, s->rad, s->nrad);
    for (i = 0; i < s->nrad; i++) {
        const radio *a = &s->rad[i];
        if (a->sites == 0)
            continue;
        mask |= 1u << a->index;
        if (a->chan != NONE)
            entry_place(r, s, a);
    }
    if (mask == 0)
        return 0;
    if (s->tx != NO_TX)
        restart(r, s->tx);
    if (s->couples)
        relay_gone(r, slot);
    at_once(r, slot, mask);
    return 0;
}

/* The radios as they shall be; -1 when the set is none. *same: those that are
 * as they were. */
static int radios_read(const station *s, const router_radio *in, size_t n, radio *out, uint32_t *same)
{
    uint32_t seen = 0;
    size_t i;
    unsigned k;
    *same = 0;
    for (i = 0; i < n; i++) {
        const radio *old;
        radio *a = &out[i];
        memset(a, 0, sizeof *a);
        if (in[i].index >= ROUTER_RADIOS || (seen >> in[i].index & 1u) || in[i].nsites > ROUTER_SITES ||
            in[i].freq_khz > MAX_KHZ)
            return -1;
        seen |= 1u << in[i].index;
        for (k = 0; k < in[i].nsites; k++) {
            if (in[i].site[k] >= ROUTER_SITES)
                return -1;
            a->sites |= (uint64_t)1 << in[i].site[k];
        }
        a->khz = router_channel(in[i].freq_khz);
        a->index = in[i].index;
        a->flags = in[i].flags & (ROUTER_RX | ROUTER_TX);
        a->group = in[i].group;
        a->chan = NONE;
        old = radio_at(s, a->index);
        if (old && old->khz == a->khz && old->flags == a->flags && old->group == a->group && old->sites == a->sites)
            *same |= 1u << a->index;
    }
    balls_of(s, out, n);
    return 0;
}

/* The receivers that another radio of their group repeats on another channel. */
static uint32_t coupled_in(const radio *a, size_t n)
{
    uint32_t m = 0;
    size_t i, j;
    for (i = 0; i < n; i++)
        for (j = 0; j < n && a[i].group && hears(&a[i]); j++)
            if (a[j].group == a[i].group && (a[j].flags & ROUTER_TX) && a[j].khz && a[j].khz != a[i].khz)
                m |= 1u << a[i].index;
    return m;
}

int router_set_radios(radio_router *r, uint32_t number, const router_radio *in, size_t n)
{
    station *s = station_get(r, number);
    uint32_t slot = number & SLOT_MASK, same = 0, changed = 0;
    radio tmp[ROUTER_RADIOS], *a = NULL;
    int coupling = 0;
    size_t i, k;
    if (s == NULL || n > ROUTER_RADIOS || radios_read(s, in, n, tmp, &same) != 0)
        return -1;
    for (i = 0; i < n; i++) {
        changed |= 1u << tmp[i].index;
        coupling |= tmp[i].group && !(same >> tmp[i].index & 1u);
    }
    for (i = 0; i < s->nrad; i++) {
        changed |= 1u << s->rad[i].index;
        coupling |= s->rad[i].group && !(same >> s->rad[i].index & 1u);
    }
    changed &= ~same;
    if (changed == 0)
        return 0;

    /* What can fail. */
    if (n) {
        a = mem(r, NULL, 0, n * sizeof *a);
        if (a == NULL)
            return -1;
    }
    for (i = 0; i < n; i++) {
        uint32_t ci;
        if ((same >> tmp[i].index & 1u) || !hears(&tmp[i]))
            continue;
        ci = chan_get(r, tmp[i].khz);
        if (ci == NONE || chan_reserve(r, ci) != 0) {
            if (ci != NONE)
                chan_gc(r, ci);
            for (k = 0; k < i; k++)
                if (tmp[k].chan != NONE) {
                    r->chan[tmp[k].chan].reserved--;
                    chan_gc(r, tmp[k].chan);
                }
            mem(r, a, n * sizeof *a, 0);
            return -1;
        }
        tmp[i].chan = ci;
    }

    /* What cannot. */
    if (s->couples)
        relay_gone(r, slot);
    silence(r, slot, changed);
    if (s->tx_mask & changed) {
        uint32_t ti = s->tx, g;
        for (g = r->tx[ti].nleg; g-- > 0;)
            if (r->tx[ti].leg[g].sta == slot)
                leg_less(r, ti, g, changed);
        s->tx_mask &= ~changed;
        restart(r, ti);
    }
    for (i = 0; i < s->nrad; i++)
        if ((changed >> s->rad[i].index & 1u) && s->rad[i].chan != NONE)
            entry_del(r, &s->rad[i]);
    s->moving = 0;
    for (i = 0; i < n; i++) {
        if (same >> tmp[i].index & 1u) {
            const radio *old = radio_at(s, tmp[i].index);
            tmp[i].chan = old->chan;
            tmp[i].at = old->at;
        }
        if (tmp[i].chan != NONE && tmp[i].sites == 0)
            s->moving = 1;
        a[i] = tmp[i];
    }
    mem(r, s->rad, s->nrad * sizeof *s->rad, 0);
    r->nradios += (uint32_t)n - s->nrad;
    s->rad = a;
    s->nrad = (uint8_t)n;
    s->rev = ++r->rev;
    s->couples = coupled_in(a, n);
    for (i = 0; i < n; i++) {
        if (a[i].chan == NONE)
            continue;
        if (changed >> a[i].index & 1u)
            entry_add(r, slot, &a[i]);
        else
            entry_ref(r, slot, &a[i]);
    }
    if (s->moving)
        pos_fresh(r, s, 0);
    at_once(r, slot, changed | (coupling ? s->couples : 0u));
    return 0;
}

void router_moved(radio_router *r, uint32_t number)
{
    station *s = station_get(r, number);
    uint32_t mask = 0;
    unsigned i;
    if (s == NULL)
        return;
    pos_fresh(r, s, 1);
    s->rev = ++r->rev;
    for (i = 0; i < s->nrad; i++)
        if (s->rad[i].sites == 0)
            mask |= 1u << s->rad[i].index;
    if (s->tx_mask & mask)
        restart(r, s->tx);
    at_once(r, number & SLOT_MASK, mask);
}

/* A slot and a number for a transmission; NONE: out of memory. */
static uint32_t tx_open(radio_router *r)
{
    uint32_t ti = r->tx_free;
    tx *t;
    if (r->tx_live >= MAX_TX)
        return NONE;
    if (ti == NONE) {
        t = grown(r, r->tx, &r->captx, r->ntx + 1u, sizeof *t);
        if (t == NULL)
            return NONE;
        r->tx = t;
        ti = r->ntx++;
        memset(&r->tx[ti], 0, sizeof r->tx[ti]);
    } else {
        r->tx_free = r->tx[ti].next;
    }
    t = &r->tx[ti];
    do
        r->next_num = r->next_num % 65535u + 1u;
    while (r->by_num[r->next_num] != NO_TX);
    t->num = (uint16_t)r->next_num;
    t->used = 1;
    t->phase = PASS_START;
    t->whole = t->again = t->hurry = 0;
    t->turn = TURN;
    t->rev = ++r->rev;
    t->stamp = t->seen = 0;
    r->by_num[t->num] = (uint16_t)ti;
    r->tx_live++;
    q_in(r, ti, Q_NEW);
    return ti;
}

uint32_t router_tx_begin(radio_router *r, uint32_t number, uint32_t radio_mask, uint32_t now)
{
    station *s = station_get(r, number);
    uint32_t slot = number & SLOT_MASK, ti, mask = 0, num;
    unsigned i;
    r->now = now;
    if (s == NULL || s->tx != NO_TX)
        return 0;
    for (i = 0; i < s->nrad; i++)
        if ((s->rad[i].flags & ROUTER_TX) && s->rad[i].khz)
            mask |= 1u << s->rad[i].index;
    mask &= radio_mask;
    if (mask == 0 || (ti = tx_open(r)) == NONE)
        return 0;
    r->tx[ti].sta = slot;
    s->tx = (uint16_t)ti;
    for (i = 0; i < s->nrad; i++)
        if ((mask >> s->rad[i].index & 1u) &&
            leg_add(r, ti, slot, &s->rad[i], RADIO_Q_CLEAN) != 0) {
            tx_close(r, ti);
            return 0;
        }
    num = r->tx[ti].num;
    if (s->couples & mask)
        relay_gone(r, slot);
    s->tx_mask = mask;
    s->rev = ++r->rev;
    silence(r, slot, mask);
    if (borrow(r, ROUTER_BEGIN_PATHS)) {
        serve(r, ti);
        repay(r);
    }
    return num;
}

void router_tx_end(radio_router *r, uint32_t num)
{
    uint32_t ti, slot, mask;
    if (num == 0 || num > 65535u || (ti = r->by_num[num]) == NO_TX)
        return;
    slot = r->tx[ti].sta;
    mask = r->sta[slot].tx_mask;
    tx_close(r, ti);
    at_once(r, slot, mask);
}

const router_listener *router_tx_listeners(radio_router *r, uint32_t num, size_t *n)
{
    const tx *t;
    *n = 0;
    if (num == 0 || num > 65535u || r->by_num[num] == NO_TX)
        return NULL;
    t = &r->tx[r->by_num[num]];
    *n = t->n;
    return t->l;
}

/* The copies of the positions in the channels: every station's once in
 * ROUTER_SWEEP_MS, a share of them each tick. */
static void sweep(radio_router *r)
{
    uint32_t ms = r->ticked ? r->now - r->swept_ms : 0u;
    uint64_t due;
    uint32_t n;
    r->ticked = 1;
    r->swept_ms = r->now;
    if (r->nsta == 0)
        return;
    if (ms > ROUTER_SWEEP_MS / 4u)
        ms = ROUTER_SWEEP_MS / 4u; /* a stall is not made worse */
    due = (uint64_t)r->nsta * ms + r->sweep_rest;
    r->sweep_rest = (uint32_t)(due % ROUTER_SWEEP_MS);
    for (n = (uint32_t)(due / ROUTER_SWEEP_MS); n > 0; n--) {
        if (r->sweep_at >= r->nsta)
            r->sweep_at = 0;
        if (r->sta[r->sweep_at].moving)
            pos_fresh(r, &r->sta[r->sweep_at], 0);
        r->sweep_at++;
    }
}

/* A share of the budget is put aside, one part in so many; 0: none. */
typedef struct {
    size_t left;
    int64_t work;
} held;

static held hold(radio_router *r, int parts)
{
    held h = {0, 0};
    if (parts && r->work > 0) {
        h.left = r->left / (size_t)parts;
        h.work = r->work / parts;
        r->left -= h.left;
        r->work -= h.work;
    }
    return h;
}

static void give(radio_router *r, held h)
{
    r->left += h.left;
    r->work += h.work;
}

static void serve_queue(radio_router *r, unsigned q)
{
    uint32_t ti;
    while (r->left > 0 && r->work > 0 && (ti = r->q[q].head) != NONE &&
           (q != Q_DUE || (int32_t)(r->now - r->tx[ti].due) >= 0))
        serve(r, ti);
}

size_t router_tick(radio_router *r, uint32_t now, size_t max_paths)
{
    uint64_t before = r->paths;
    held kept = {0, 0};
    uint32_t due, gone = r->ticked ? now - r->swept_ms : 0u; /* since the last one */
    r->now = now;
    r->spare = ROUTER_SPARE_PATHS;
    sweep(r);
    gone = gone < EXTRA_MOST / EXTRA_MS ? gone * EXTRA_MS : EXTRA_MOST;
    r->extra = r->extra + gone < EXTRA_MOST ? r->extra + gone : EXTRA_MOST;
    budget(r, max_paths);
    due = r->q[Q_DUE].head;
    /* The new ones first, but not until the others are never looked at. */
    if (r->q[Q_LONG].head != NONE || (due != NONE && (int32_t)(now - r->tx[due].due) >= (int32_t)ROUTER_REFRESH_MS))
        kept = hold(r, 4);
    serve_queue(r, Q_NEW);
    serve_queue(r, Q_SOON);
    give(r, kept);
    /* Half for those that need no more than a turn, if they need it. */
    kept = hold(r, r->q[Q_LONG].head != NONE ? 2 : 0);
    serve_queue(r, Q_DUE);
    give(r, kept);
    serve_queue(r, Q_LONG);
    serve_queue(r, Q_DUE);
    serve_queue(r, Q_NEW);
    serve_queue(r, Q_SOON);
    return (size_t)(r->paths - before);
}

uint32_t router_next(const radio_router *r, uint32_t now)
{
    uint32_t ti = r->q[Q_DUE].head;
    int32_t ms;
    if (r->q[Q_NEW].head != NONE || r->q[Q_SOON].head != NONE || r->q[Q_LONG].head != NONE)
        return 0;
    if (ti == NONE)
        return ROUTER_REFRESH_MS;
    ms = (int32_t)(r->tx[ti].due - now);
    return ms <= 0 ? 0 : (uint32_t)ms < ROUTER_REFRESH_MS ? (uint32_t)ms : ROUTER_REFRESH_MS;
}

void router_get_stats(const radio_router *r, router_stats *out)
{
    uint32_t ti, q;
    memset(out, 0, sizeof *out);
    out->stations = r->nlive;
    out->radios = r->nradios;
    out->channels = r->map_n;
    out->transmissions = r->tx_live;
    out->listeners = r->nlisten;
    out->paths = r->paths;
    out->refreshes = r->refreshes;
    out->candidates = r->candidates;
    out->no_memory = r->no_memory;
    out->memory = r->memory;
    out->work = r->worked;
    for (q = 0; q < Q_COUNT; q++)
        for (ti = q == Q_DUE ? NONE : r->q[q].head; ti != NONE; ti = r->tx[ti].next)
            if (!r->tx[ti].whole)
                out->incomplete++;
            else if ((int32_t)(r->now - r->tx[ti].due) >= (int32_t)ROUTER_REFRESH_MS)
                out->overdue++;
    for (ti = r->q[Q_DUE].head; ti != NONE; ti = r->tx[ti].next) {
        if ((int32_t)(r->now - r->tx[ti].due) < (int32_t)ROUTER_REFRESH_MS)
            break; /* they are in order */
        out->overdue++;
    }
}

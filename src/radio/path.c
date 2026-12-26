/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A path from end to end: far.c has the budget and the smooth earth, for
 * eight receivers at a time; what is left for here is the terrain, for those
 * it can matter to. */
#include "radio/path.h"

#include <math.h>

#include "radio/hf.h"
#include "radio/internal.h"

#define BB TERRAIN_BLOCK_BITS

static double db(double x) { return 10.0 * log10(x); }
static double from_db(double x) { return exp(x * (2.302585092994046 / 10.0)); }

/* ---- the ends ---------------------------------------------------------------------- */

/* The terrain grid has one height for a cell, one that stands for its higher
 * ground, and not the ground under an antenna: an airfield in a valley may be
 * hundreds of metres below it. So the ground under an antenna is taken to be
 * the lowest of the cells around it (nine around each point of the grid, and
 * evenly from one point to the next), and an antenna below that is lifted
 * to RADIO_MAST_M above it for the search of the profile: it is never buried,
 * and flat country does not block itself. How far a smooth earth lets it reach
 * still goes by the altitude it gave, so a lift never helps beyond that.
 * Every height that goes into a formula is RADIO_MAST_M at least by this:
 * P.526 section 3.2 divides by 0 where both are 0. */
typedef struct {
    radio_knot at;
    double alt;    /* as given, but RADIO_MAST_M above the sea at least; metres */
    double height; /* lifted */
    double around; /* no lower than its own cell */
    double low;    /* lowest ground near, -1 not looked up yet */
} end_point;

static double altitude(const radio_pos *p)
{
    double alt = p->alt_cm * 0.01;
    return alt > RADIO_MAST_M ? alt : RADIO_MAST_M;
}

static double end_low(const terrain *t, end_point *e)
{
    if (e->low < 0.0)
        e->low = radio_lowest_near(t, &e->at);
    return e->low;
}

/* block: that of the position. */
static void end_of(end_point *e, const terrain *t, terrain_node block, const radio_pos *p, double alt)
{
    radio_knot_at(&e->at, p->lat, p->lon, t->bits);
    e->alt = e->height = alt;
    e->around = block.max;
    e->low = block.max > 0 ? -1.0 : 0.0;
    if (alt >= e->around + RADIO_MAST_M)
        return;
    e->around = terrain_height(t, p->lat, p->lon);
    if (alt < e->around + RADIO_MAST_M && alt < end_low(t, e) + RADIO_MAST_M)
        e->height = e->low + RADIO_MAST_M;
}

/* Any fixed order of the ends will do for the same loss both ways. The lower
 * end first is the quicker one. */
static int in_order(const end_point *a, const end_point *b)
{
    if (a->height != b->height)
        return a->height < b->height;
    if (a->alt != b->alt)
        return a->alt < b->alt;
    if (a->at.z != b->at.z)
        return a->at.z < b->at.z;
    if (a->at.x != b->at.x)
        return a->at.x < b->at.x;
    return a->at.y <= b->at.y;
}

/* ---- the terrain's part ------------------------------------------------------------- */

static int clear_over(const radio_wave *w, double length, double a, double b)
{
    return a > 0.0 && b > 0.0 && radio_smooth_clear(w, length, a < b ? a : b, a < b ? b : a);
}

/* P.526 section 4.5.2: the knife edge of the profile, plus what a spherical
 * earth through its middle heights loses more than a knife edge of that shape.
 * Eq. 66 takes the difference only where it is above 0. Here it always counts,
 * and a smooth earth has just the spherical earth's loss: that is nearer to
 * the exact series for a sphere, and to ITU-R P.528. It matters between two
 * airliners at each other's horizon, where the correction of eq. 57, made for
 * antennas near the ground, puts the knife edge 10 dB above the sphere.
 * sea: the share of the path over it, set only where the loss depends on it. */
static double terrain_loss(const terrain *t, const radio_wave *w, end_point *a, end_point *z, double *sea)
{
    double scale, clear, loss, part, ha, hb, la, lb, length;
    radio_course c;
    radio_profile p = {0};
    radio_smooth s;
    if (!in_order(a, z)) {
        end_point *swap = a;
        a = z;
        z = swap;
    }
    radio_course_between(&c, &a->at, &z->at);
    length = c.length;
    if (length <= 0.0)
        return 0.0;
    ha = a->height;
    hb = z->height;
    scale = 2.0 * length / w->length;
    clear = RADIO_NU_CLEAR * RADIO_NU_CLEAR / scale;
    p.length = length;
    p.ha = ha;
    p.hb = hb;
    p.q = clear;
    if (!radio_smooth_clear(w, length, ha, hb)) {
        radio_smooth_of(&s, length, ha, hb);
        p.over = s.over;
        p.sa = s.sa;
        p.sb = s.sb;
        if (!s.over && s.q < clear)
            p.q = s.q;
    }
    radio_profile_search(t, &c, &p);
    loss = p.over ? radio_bullington(sqrt(scale * p.sa * p.sb), length)
                  : p.q < clear ? radio_bullington(-sqrt(scale * p.q), length) : 0.0;
    /* Between the ends' own cells there is no ground left on a path of two
     * cells. What it does there comes on until the path is one longer, so that
     * nothing jumps. */
    part = length * t->cols * (0.5 / (3.14159265358979323846 * RADIO_EARTH_M * RADIO_END_CELLS)) - 2.0;
    part = part < 0.0 ? 0.0 : part < 1.0 ? part : 1.0;
    loss *= part;

    /* The surface is never above the ground at either end (eq. 63), so if one
     * through both of those is clear there is nothing to add. */
    if (clear_over(w, length, ha - a->around, hb - z->around) ||
        clear_over(w, length, ha - end_low(t, a), hb - end_low(t, z)))
        return loss;
    radio_profile_fit(t, &c, &la, &lb, sea);
    if (p.over && !clear_over(w, length, ha - fmin(la, a->low), hb - fmin(lb, z->low))) { /* eq. 61 and 62 */
        radio_profile_top(t, &c, &p);
        if (p.top > 0.0) {
            la -= part * p.top * p.ta / (p.ta + p.tb);
            lb -= part * p.top * p.tb / (p.ta + p.tb);
        }
    }
    la = ha - fmin(la, a->low);
    lb = hb - fmin(lb, z->low);
    if (clear_over(w, length, la, lb))
        return loss;
    radio_smooth_of(&s, length, la, lb);
    return loss + radio_spherical(w, *sea, length, la, lb) - radio_smooth_bullington(w, &s, length);
}

/* ---- VHF ------------------------------------------------------------------------------- */

/* The transmitter of a batch, with what the terrain says about it. */
typedef struct {
    end_point end;
    int ready;
} sender;

static terrain_node block_of(const terrain *t, const radio_pos *p)
{
    uint32_t row = p->lat >> (32u - t->bits + BB), rows = t->rows >> BB;
    return terrain_node_at(t, BB, row < rows ? row : rows - 1u, p->lon >> (32u - t->bits + BB));
}

/* Most paths between aircraft end here. */
static int above(const terrain *t, const radio_wave *w, const radio_batch *x, unsigned i, terrain_node here,
                 terrain_node there)
{
    radio_ray y;
    y.lat1 = x->lat1;
    y.lon1 = x->lon1;
    y.lat2 = x->lat[i];
    y.lon2 = x->lon[i];
    y.length = (double)x->length[i];
    y.h1 = (double)x->alt1;
    y.h2 = (double)x->alt[i];
    y.clear = (double)x->clear[i];
    y.ground1 = here.max;
    y.ground2 = there.max;
    return radio_over_all(t, w, &y);
}

static void vhf(const terrain *t, const radio_band *b, sender *from, const radio_pos *tx, const radio_pos *rx, unsigned n,
                radio_link *out)
{
    terrain_node block[RADIO_LANES] = {{0, 0}}, here = {0, 0};
    radio_batch x;
    end_point to;
    unsigned i;
    if (t != NULL)
        here = block_of(t, tx);
    x.n = n;
    x.lat1 = tx->lat < 0x80000000u ? tx->lat : 0x80000000u;
    x.lon1 = tx->lon;
    x.alt1 = (float)altitude(tx);
    x.ground1 = tx->ground;
    for (i = 0; i < n; i++) {
        const radio_pos *p = &rx[i];
        double alt = altitude(p);
        x.lat[i] = p->lat < 0x80000000u ? p->lat : 0x80000000u;
        x.lon[i] = p->lon;
        x.alt[i] = (float)alt;
        x.ground[i] = p->ground;
        if (t != NULL) {
            block[i] = block_of(t, p);
            alt -= p->ground ? 0.0 : radio_mean_near(t, p->lat, p->lon); /* the ground's noise is the same at any height */
        }
        x.above[i] = (float)alt;
    }
    /* Empty lanes repeat the last receiver: whatever else was in them might
     * lie beyond the horizon, which takes longer. */
    for (; i < RADIO_LANES; i++) {
        x.lat[i] = x.lat[n - 1u];
        x.lon[i] = x.lon[n - 1u];
        x.alt[i] = x.alt[n - 1u];
        x.ground[i] = x.ground[n - 1u];
        x.above[i] = x.above[n - 1u];
    }
    radio_far(b, &x);
    for (i = 0; i < n; i++) {
        double loss = (double)x.bare_db[i], bare = loss, snr;
        /* Neither what is lost over a smooth earth nor what is over all ground
         * needs the terrain, and those are most: the result is the same. */
        if (t != NULL && !x.lost[i] && !(x.clear[i] > (float)t->highest) && !above(t, &b->wave, &x, i, here, block[i])) {
            double sea = 0.0, all;
            if (!from->ready) {
                end_of(&from->end, t, here, tx, altitude(tx));
                from->ready = 1;
            }
            end_of(&to, t, block[i], &rx[i], altitude(&rx[i]));
            all = terrain_loss(t, &b->wave, &from->end, &to, &sea);
            if (sea > 0.0 && bare > 0.0)
                bare = radio_spherical(&b->wave, sea, (double)x.length[i], (double)x.alt1, (double)x.alt[i]);
            /* A mountain between two stations can make up for some of the
             * bulge of the earth; that is not counted, so radio_reach_cm
             * holds everywhere. */
            loss = all > bare ? all : bare;
        }
        snr = (double)x.snr_db[i] - (double)x.free_db[i] - loss;
        out[i].dist_cm = (uint32_t)((double)x.length[i] * 100.0 + 0.5);
        out[i].loss_db = (float)((double)x.free_db[i] + loss);
        out[i].terrain_db = (float)(loss - bare);
        out[i].snr_db = (float)snr;
        out[i].quality = radio_quality(out[i].snr_db, 0);
        out[i].why = RADIO_HEARD;
        if (out[i].quality == RADIO_Q_NONE)
            out[i].why = snr + loss - bare >= (double)RADIO_SNR_EDGE ? RADIO_TERRAIN : RADIO_FAR;
    }
}

/* ---- HF ----------------------------------------------------------------------------------- */

/* Peak envelope powers: an aircraft's 400 W, the most of ICAO Annex 10 vol. III
 * part II, 2.4.1.8 (and what transport aircraft have), and the 5 kW of oceanic
 * ground stations (2.4.1.8.1 allows 6 kW). */
#define HF_AIR_DBM 56.0
#define HF_GROUND_DBM 67.0
/* The ground's antennas are directional: ITU-R F.1610 table 3 has rotatable
 * log-periodic ones at 8 to 12 dBi for ground-to-air. The gain counts both
 * ways. Noise comes from all around and is no stronger for it (P.372 section 5
 * says not to reckon with directivity there). */
#define HF_GROUND_DBI 10.0
#define HF_GROUND_LINE_DB 1.0
/* An aircraft's antenna is a slot or shunt in the tail, far shorter than the
 * wave: what it and its coupler lose is our estimate, no source has a figure.
 * (Radio Regulations appendix 27, 27/60, reckons with 2 dB, for interference:
 * the most it can be heard.) Listening it loses as much of the outside noise,
 * and only the receiver's own noise counts for more. */
#define HF_AIR_LINE_DB 10.0
#define HF_FIGURE_DB 12.0
#define HF_NOISE_DBM (-173.98 + 34.47) /* k T0 in the 2.8 kHz of a sideband */
/* Speech, as a VU meter reads it, against a tone of the peak power: ITU-R F.339
 * table 1, note 18, whose "just usable" is RADIO_SNR_EDGE. */
#define HF_SPEECH_DB (-6.0)

/* What the receivers of one transmission have in common. */
typedef struct {
    hf_sky sky;
    hf_end tx;
    radio_knot at;
} hf_sender;

/* The same course either way, so that it crosses the same sea. */
static void hf_course(radio_course *c, const radio_knot *a, const radio_knot *b)
{
    int swap = a->z != b->z ? a->z > b->z : a->x != b->x ? a->x > b->x : a->y > b->y;
    radio_course_between(c, swap ? b : a, swap ? a : b);
}

static void hf(const terrain *t, const hf_sender *from, float mhz, const radio_pos *tx, const radio_pos *rx, radio_link *out)
{
    radio_knot z;
    radio_course c;
    hf_end end;
    hf_result h;
    float sea = 0.0f;
    double noise, budget;
    radio_knot_at(&z, rx->lat, rx->lon, t != NULL ? t->bits : 0);
    hf_course(&c, &from->at, &z);
    if (t != NULL)
        sea = (float)radio_sea_share(t, &c);
    hf_end_at(&from->sky, rx, 1, &end);
    hf_between(&from->sky, &from->tx, &end, c.length * 1e-3, sea, mhz, &h);
    noise = from_db((double)h.noise_fa_db) - 1.0 + from_db(HF_FIGURE_DB + (rx->ground ? HF_GROUND_LINE_DB : HF_AIR_LINE_DB));
    budget = (tx->ground ? HF_GROUND_DBM + HF_GROUND_DBI - HF_GROUND_LINE_DB : HF_AIR_DBM - HF_AIR_LINE_DB) +
             (rx->ground ? HF_GROUND_DBI : 0.0) + HF_SPEECH_DB;
    out->dist_cm = (uint32_t)(c.length * 100.0 + 0.5);
    out->loss_db = h.loss_db;
    out->terrain_db = 0.0f;
    out->snr_db = (float)(budget - (double)h.loss_db - HF_NOISE_DBM - db(noise));
    out->quality = radio_quality(out->snr_db, 0);
    out->why = RADIO_HEARD;
    if (out->quality == RADIO_Q_NONE)
        out->why = h.why != RADIO_HEARD ? h.why : (uint8_t)RADIO_FAR;
}

/* ---- the interface -------------------------------------------------------------------- */

#define HF_BELOW 30000000u

void radio_path_many(const terrain *t, const radio_env *env, const radio_pos *tx, uint32_t freq_hz,
                     const radio_pos *rx, size_t n, radio_link *out)
{
    radio_band b;
    sender from;
    size_t i;
    if (n == 0)
        return;
    if (freq_hz < HF_BELOW) {
        hf_sender h;
        hf_sky_at(env, &h.sky);
        hf_end_at(&h.sky, tx, 0, &h.tx);
        radio_knot_at(&h.at, tx->lat, tx->lon, t != NULL ? t->bits : 0);
        for (i = 0; i < n; i++)
            hf(t, &h, (float)(freq_hz * 1e-6), tx, &rx[i], &out[i]);
        return;
    }
    radio_band_of(&b, freq_hz);
    from.ready = 0;
    for (i = 0; i < n; i += RADIO_LANES)
        vhf(t, &b, &from, tx, rx + i, n - i < RADIO_LANES ? (unsigned)(n - i) : RADIO_LANES, out + i);
}

void radio_path(const terrain *t, const radio_env *env, const radio_pos *tx, const radio_pos *rx,
                uint32_t freq_hz, radio_link *out)
{
    radio_path_many(t, env, tx, freq_hz, rx, 1, out);
}

uint32_t radio_reach_cm(const radio_pos *tx, int32_t rx_alt_cm, int rx_ground, uint32_t freq_hz)
{
    double ha = altitude(tx), hb = rx_alt_cm * 0.01, most, land, sea;
    radio_band b;
    if (freq_hz < HF_BELOW)
        return UINT32_MAX;
    radio_band_of(&b, freq_hz);
    hb = hb > RADIO_MAST_M ? hb : RADIO_MAST_M;
    most = b.base_db[tx->ground != 0] - db(b.noise_own[rx_ground != 0] + radio_noise(&b, rx_ground != 0, hb)) -
           (double)(RADIO_SNR_EDGE - RADIO_SNR_HYST) + 0.05;
    land = radio_horizon(&b.wave, 0, ha, hb, most);
    sea = radio_horizon(&b.wave, 1, ha, hb, most);
    land = (land > sea ? land : sea) * 100.0;
    return land < 4294967295.0 ? (uint32_t)land : UINT32_MAX;
}

#define Q_PER_DB ((float)(RADIO_Q_CLEAN - RADIO_Q_EDGE) / (RADIO_SNR_CLEAN - RADIO_SNR_EDGE))

uint8_t radio_quality(float snr_db, int open)
{
    if (!(snr_db >= (open ? RADIO_SNR_EDGE - RADIO_SNR_HYST : RADIO_SNR_EDGE)))
        return RADIO_Q_NONE;
    if (snr_db <= RADIO_SNR_EDGE)
        return RADIO_Q_EDGE;
    if (snr_db >= RADIO_SNR_CLEAN)
        return RADIO_Q_CLEAN;
    return (uint8_t)((float)RADIO_Q_EDGE + (snr_db - RADIO_SNR_EDGE) * Q_PER_DB + 0.5f);
}

float radio_snr(uint8_t quality)
{
    if (quality < RADIO_Q_EDGE)
        return -99.0f;
    return RADIO_SNR_EDGE + (float)(quality - RADIO_Q_EDGE) / Q_PER_DB;
}

uint8_t radio_quality_relay(uint8_t a, uint8_t b)
{
    double noise;
    if (a < RADIO_Q_EDGE || b < RADIO_Q_EDGE)
        return RADIO_Q_NONE;
    noise = from_db(-(double)radio_snr(a)) + from_db(-(double)radio_snr(b));
    /* The second carrier opens the squelch, whatever it brings along. */
    return radio_quality((float)-db(noise), 1) != RADIO_Q_NONE ? radio_quality((float)-db(noise), 1) : (uint8_t)RADIO_Q_EDGE;
}

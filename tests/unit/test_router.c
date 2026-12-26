/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The voice router (radio/router.h) against a model that knows no short cuts:
 * it asks radio_path about every pair of places on a channel. Random worlds
 * of aircraft and ground stations are tuned, moved, keyed, coupled and
 * dropped; after each step every list must be the model's, listener by
 * listener and byte by byte, with the vector scan and with the plain one.
 * Then each rule by itself, budgets, and every allocation failing in turn. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "radio/path.h"
#include "radio/router.h"
#include "radio/terrain.h"
#include "suites.h"

#define DEG (4294967296.0 / 360.0)
#define FT 30.48
#define PLENTY 1000000u

static uint64_t rng;

static uint64_t rnd(void)
{
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    return rng * 0x2545f4914f6cdd1du;
}

static double uniform(void) { return (double)(rnd() >> 11) / 9007199254740992.0; }
static unsigned pick(unsigned n) { return (unsigned)(rnd() % n); }

static radio_pos at(double lat, double lon, double alt_ft, int ground)
{
    radio_pos p;
    memset(&p, 0, sizeof p);
    p.lat = (uint32_t)((lat + 90.0) * DEG);
    p.lon = (uint32_t)(int64_t)(lon * DEG);
    p.alt_cm = (int32_t)(alt_ft * FT);
    p.ground = (uint8_t)ground;
    return p;
}

/* ---- the world and its model -------------------------------------------------- */

#define MAX_ST 64

typedef struct {
    int used;
    uint32_t number;
    int has_pos;
    radio_pos pos;
    router_radio radio[ROUTER_RADIOS];
    unsigned nradio;
    radio_pos site[ROUTER_SITES];
    unsigned nsite;
    uint32_t tx, tx_mask; /* its transmission and the radios it is on */
    /* what the model's lists had last: hysteresis */
    uint32_t open[MAX_ST], direct[MAX_ST]; /* of the talker's transmission, by listener */
    /* what router_change_fn told */
    int told[MAX_ST];
} model_station;

typedef struct {
    radio_router *r;
    const terrain *t;
    radio_env env;
    int have_env;
    model_station st[MAX_ST];
    unsigned n; /* slots in play */
    uint32_t now;
    unsigned asked;
    int bad;
} world;

typedef struct {
    uint32_t open, direct;
    uint8_t q[ROUTER_RADIOS];
} hearing;

static int world_pos(void *ctx, void *user, radio_pos *out)
{
    world *w = ctx;
    const model_station *s = user;
    w->asked++;
    if (!s->has_pos)
        return -1;
    *out = s->pos;
    return 0;
}

static void world_change(void *ctx, uint32_t tx, const router_listener *l, int on)
{
    world *w = ctx;
    const model_station *s = l->user;
    unsigned i, me = (unsigned)(s - w->st);
    for (i = 0; i < MAX_ST; i++)
        if (w->st[i].tx == tx)
            break;
    T_ASSERT(i < MAX_ST && me < MAX_ST);
    if (i == MAX_ST || me >= MAX_ST)
        return;
    T_ASSERT(w->st[i].told[me] == !on); /* never twice the same */
    T_EQ_INT(l->station, s->number);
    w->st[i].told[me] = on;
}

static void world_open(world *w, const terrain *t, unsigned n)
{
    memset(w, 0, sizeof *w);
    w->t = t;
    w->n = n;
    w->now = (uint32_t)rnd();
    w->r = router_new(t, world_pos, w);
    T_ASSERT(w->r != NULL);
    if (w->r)
        router_on_change(w->r, world_change, w);
}

static uint32_t channel_of(const router_radio *a) { return a->freq_khz ? router_channel(a->freq_khz) : 0; }

/* The best SNR between two radios over every pair of places. */
static float best_snr(const world *w, const model_station *a, const router_radio *ra, const model_station *b,
                      const router_radio *rb)
{
    float best = -9999.0f;
    unsigned i, j;
    for (i = 0; i < (ra->nsites ? ra->nsites : 1u); i++) {
        radio_pos p = a->pos;
        if (ra->nsites ? ra->site[i] >= a->nsite : !a->has_pos)
            continue;
        if (ra->nsites) {
            p = a->site[ra->site[i]];
            p.ground = 1;
        }
        for (j = 0; j < (rb->nsites ? rb->nsites : 1u); j++) {
            radio_pos q = b->pos;
            radio_link k;
            if (rb->nsites ? rb->site[j] >= b->nsite : !b->has_pos)
                continue;
            if (rb->nsites) {
                q = b->site[rb->site[j]];
                q.ground = 1;
            }
            radio_path(w->t, w->have_env ? &w->env : NULL, &p, &q, channel_of(ra) * 1000u, &k);
            if (k.snr_db > best)
                best = k.snr_db;
        }
    }
    return best;
}

static int may_hear(const model_station *s, const router_radio *a)
{
    return (a->flags & ROUTER_RX) && a->freq_khz && !(s->tx_mask >> a->index & 1u);
}

/* What of the talker's own signal the station hears. */
static void model_direct(const world *w, unsigned talker, unsigned me, uint32_t was, hearing *h)
{
    const model_station *t = &w->st[talker], *s = &w->st[me];
    unsigned i, j;
    memset(h, 0, sizeof *h);
    for (i = 0; i < s->nradio; i++) {
        const router_radio *a = &s->radio[i];
        for (j = 0; j < t->nradio && may_hear(s, a); j++) {
            const router_radio *b = &t->radio[j];
            uint8_t q;
            if (!(t->tx_mask >> b->index & 1u) || channel_of(a) != channel_of(b))
                continue;
            q = radio_quality(best_snr(w, t, b, s, a), (int)(was >> a->index & 1u));
            if (q > h->q[a->index])
                h->q[a->index] = q;
        }
        if (h->q[a->index])
            h->direct |= 1u << a->index;
    }
    h->open = h->direct;
}

/* All that a talker's transmission does, from scratch. */
static void model_hear(const world *w, unsigned talker, const uint32_t *open, const uint32_t *direct, hearing *out)
{
    static hearing first[MAX_ST];
    const model_station *t = &w->st[talker];
    unsigned me, c, i, j, k;
    for (me = 0; me < w->n; me++) {
        memset(&first[me], 0, sizeof first[me]);
        if (me != talker && w->st[me].used)
            model_direct(w, talker, me, direct[me], &first[me]);
        out[me] = first[me];
    }
    (void)t;
    for (me = 0; me < w->n; me++) {
        const model_station *s = &w->st[me];
        if (me == talker || !s->used)
            continue;
        for (i = 0; i < s->nradio; i++) {
            const router_radio *a = &s->radio[i];
            for (c = 0; c < w->n && may_hear(s, a); c++) {
                const model_station *m = &w->st[c];
                if (c == talker || c == me || !m->used)
                    continue;
                for (j = 0; j < m->nradio; j++) { /* out on j what came in on k */
                    const router_radio *b = &m->radio[j];
                    uint8_t in = 0, q;
                    if (!(b->flags & ROUTER_TX) || !b->group || !b->freq_khz || channel_of(b) != channel_of(a))
                        continue;
                    for (k = 0; k < m->nradio; k++)
                        if (m->radio[k].group == b->group && channel_of(&m->radio[k]) != channel_of(b) &&
                            first[c].q[m->radio[k].index] > in)
                            in = first[c].q[m->radio[k].index];
                    if (!in)
                        continue;
                    q = radio_quality(best_snr(w, m, b, s, a), (int)(open[me] >> a->index & 1u));
                    if (!q)
                        continue;
                    q = radio_quality_relay(in, q);
                    if (q > out[me].q[a->index])
                        out[me].q[a->index] = q;
                    out[me].open |= 1u << a->index;
                }
            }
        }
    }
}

static void model_refresh(world *w, unsigned talker)
{
    static hearing h[MAX_ST];
    model_station *t = &w->st[talker];
    unsigned i;
    model_hear(w, talker, t->open, t->direct, h);
    for (i = 0; i < w->n; i++) {
        t->open[i] = h[i].open;
        t->direct[i] = h[i].direct;
    }
}

/* The router's list of the talker's transmission against the model's. */
static void compare(world *w, unsigned talker, const char *when)
{
    static hearing h[MAX_ST];
    model_station *t = &w->st[talker];
    const router_listener *l;
    size_t n, i;
    int seen[MAX_ST] = {0};
    unsigned me, k;
    /* The state is that after the refresh: the same thing again. */
    model_hear(w, talker, t->open, t->direct, h);
    l = router_tx_listeners(w->r, t->tx, &n);
    for (i = 0; i < n && !w->bad; i++) {
        const model_station *s = l[i].user;
        uint32_t left;
        me = (unsigned)(s - w->st);
        T_ASSERT(me < w->n && !seen[me]);
        if (me >= w->n)
            return;
        seen[me] = 1;
        left = h[me].open;
        t_checks++;
        if (l[i].station != s->number || left == 0 || l[i].coupled != (h[me].direct == 0) || l[i].n == 0 ||
            l[i].quality != l[i].heard[0].quality) {
            t_fail(__FILE__, __LINE__, "%s: talker %u, listener %u: open %x direct %x, listed n %u coupled %u", when,
                   talker, me, (unsigned)left, (unsigned)h[me].direct, l[i].n, l[i].coupled);
            w->bad = 1;
        }
        for (k = 0; k < l[i].n && !w->bad; k++) { /* always the best that is left */
            uint8_t best = 0;
            unsigned j, which = 0;
            for (j = ROUTER_RADIOS; j-- > 0;)
                if ((left >> j & 1u) && h[me].q[j] >= best) {
                    best = h[me].q[j];
                    which = j;
                }
            t_checks++;
            if (l[i].heard[k].radio != which || l[i].heard[k].quality != best || !(left >> which & 1u)) {
                t_fail(__FILE__, __LINE__, "%s: talker %u, listener %u, place %u: radio %u at %u, want %u at %u", when,
                       talker, me, k, l[i].heard[k].radio, l[i].heard[k].quality, which, best);
                w->bad = 1;
            }
            left &= ~(1u << which);
        }
        T_ASSERT(w->bad || left == 0 || l[i].n == ROUTER_HEARD);
    }
    for (me = 0; me < w->n && !w->bad; me++) {
        t_checks++;
        if (!seen[me] != !h[me].open || !seen[me] != !t->told[me]) {
            t_fail(__FILE__, __LINE__, "%s: talker %u, listener %u: listed %d, told %d, want %x", when, talker, me,
                   seen[me], t->told[me], (unsigned)h[me].open);
            w->bad = 1;
        }
    }
}

static void compare_all(world *w, const char *when)
{
    unsigned i;
    for (i = 0; i < w->n && !w->bad; i++)
        if (w->st[i].used && w->st[i].tx) {
            model_refresh(w, i);
            compare(w, i, when);
        }
}

/* ---- what can happen in it ------------------------------------------------------ */

/* Around 50 N 5 E, some 1,300 km across, or round a corner of the map. */
static double g_lat = 50.0, g_lon = 5.0;

static radio_pos somewhere(int ground)
{
    static const double ALT[] = {0, 0, 20, 400, 1500, 3000, 6000, 12000, 24000, 35000, 39000, 41000};
    double alt = ground ? 20.0 + uniform() * 1500.0 : ALT[pick(12)] * (0.8 + 0.4 * uniform());
    double spread = pick(3) ? 6.0 : 0.6;
    double lat = g_lat + spread * (2.0 * uniform() - 1.0);
    if (lat > 90.0)
        lat = 180.0 - lat;
    return at(lat, g_lon + 1.6 * spread * (2.0 * uniform() - 1.0), alt, ground);
}

static const uint32_t FREQ[] = {122800, 122800, 122800, 118020, 118025, 121500, 8870, 8880, 243000, 0};

static unsigned random_radios(const model_station *s, router_radio *a)
{
    unsigned n = pick(8) ? 1u + pick(3) : pick(13), i, k;
    memset(a, 0, sizeof(router_radio) * ROUTER_RADIOS);
    for (i = 0; i < n; i++) {
        a[i].index = (uint8_t)((i * 5u + 3u) % 32u);
        a[i].freq_khz = FREQ[pick(sizeof FREQ / sizeof FREQ[0])];
        a[i].flags = (uint8_t)(pick(6) ? 3u : pick(4));
        a[i].group = (uint8_t)(pick(4) ? 0u : 1u + pick(2));
        if (s->nsite && pick(8)) {
            a[i].nsites = (uint8_t)(1u + pick(s->nsite < 4u ? s->nsite : 4u));
            for (k = 0; k < a[i].nsites; k++)
                a[i].site[k] = (uint8_t)pick(s->nsite + (pick(5) == 0)); /* now and then one it does not have */
        }
    }
    return n;
}

static int radio_same(const router_radio *a, const router_radio *b)
{
    uint64_t x = 0, y = 0;
    unsigned i;
    for (i = 0; i < a->nsites; i++)
        x |= (uint64_t)1 << a->site[i];
    for (i = 0; i < b->nsites; i++)
        y |= (uint64_t)1 << b->site[i];
    return channel_of(a) == channel_of(b) && a->flags == b->flags && a->group == b->group && x == y;
}

/* These radios of a station are new, or deaf: no hysteresis. */
static void model_forget(world *w, unsigned me, uint32_t mask)
{
    unsigned i;
    for (i = 0; i < w->n; i++) {
        w->st[i].open[me] &= ~mask;
        w->st[i].direct[me] &= ~mask;
    }
}

static int tune(world *w, unsigned me, const router_radio *a, unsigned n)
{
    model_station *s = &w->st[me];
    uint32_t changed = 0;
    unsigned i, j;
    if (router_set_radios(w->r, s->number, a, n) != 0)
        return -1;
    for (i = 0; i < n; i++)
        changed |= 1u << a[i].index;
    for (j = 0; j < s->nradio; j++) {
        changed |= 1u << s->radio[j].index;
        for (i = 0; i < n; i++)
            if (a[i].index == s->radio[j].index && radio_same(&a[i], &s->radio[j]))
                break;
        if (i < n)
            changed &= ~(1u << a[i].index); /* bits of the new ones are set again below */
    }
    for (i = 0; i < n; i++) {
        int same = 0;
        for (j = 0; j < s->nradio; j++)
            same |= a[i].index == s->radio[j].index && radio_same(&a[i], &s->radio[j]);
        if (same)
            changed &= ~(1u << a[i].index);
        else
            changed |= 1u << a[i].index;
    }
    model_forget(w, me, changed);
    s->tx_mask &= ~changed;
    memmove(s->radio, a, n * sizeof *a);
    s->nradio = n;
    return 0;
}

static void create(world *w, unsigned me, int ground)
{
    model_station *s = &w->st[me];
    router_radio a[ROUTER_RADIOS];
    unsigned i, n;
    uint32_t number = router_station(w->r, s);
    if (number == ROUTER_NONE)
        return;
    memset(s, 0, sizeof *s);
    s->used = 1;
    s->number = number;
    if (ground) {
        unsigned count = pick(6) ? 1u + pick(5) : 1u + pick(64);
        for (i = 0; i < count; i++)
            s->site[i] = somewhere(1);
        if (router_set_sites(w->r, number, s->site, count) == 0)
            s->nsite = count;
    }
    s->has_pos = !ground || pick(2);
    s->pos = somewhere(ground);
    n = random_radios(s, a);
    (void)tune(w, me, a, n);
}

static void key(world *w, unsigned me)
{
    model_station *s = &w->st[me];
    uint32_t mask = pick(3) ? UINT32_MAX : (uint32_t)rnd(), can = 0;
    unsigned i;
    for (i = 0; i < s->nradio; i++)
        if ((s->radio[i].flags & ROUTER_TX) && s->radio[i].freq_khz)
            can |= mask & 1u << s->radio[i].index;
    memset(s->open, 0, sizeof s->open);
    memset(s->direct, 0, sizeof s->direct);
    memset(s->told, 0, sizeof s->told);
    s->tx = 0;
    {
        /* The callback comes before the number is known: told[] of number 0
         * would be anybody's, so listeners are told apart afterwards. */
        const router_listener *l;
        size_t n, k;
        router_on_change(w->r, NULL, NULL);
        s->tx = router_tx_begin(w->r, s->number, mask, w->now);
        router_on_change(w->r, world_change, w);
        l = router_tx_listeners(w->r, s->tx, &n);
        for (k = 0; k < n; k++)
            s->told[(const model_station *)l[k].user - w->st] = 1;
    }
    if (s->tx == 0)
        return;
    T_ASSERT(can != 0);
    s->tx_mask = can;
    model_forget(w, me, can);
    /* its own silence was not told either */
    for (i = 0; i < w->n; i++) {
        const router_listener *l;
        size_t n, k;
        if (!w->st[i].tx || i == me)
            continue;
        w->st[i].told[me] = 0;
        l = router_tx_listeners(w->r, w->st[i].tx, &n);
        for (k = 0; k < n; k++)
            if (l[k].user == s)
                w->st[i].told[me] = 1;
    }
}

static void unkey(world *w, unsigned me)
{
    model_station *s = &w->st[me];
    unsigned i;
    uint32_t tx = s->tx;
    size_t n;
    router_tx_end(w->r, tx);
    for (i = 0; i < MAX_ST; i++)
        T_ASSERT(!s->told[i]); /* all were told */
    T_ASSERT(router_tx_listeners(w->r, tx, &n) == NULL && n == 0);
    s->tx = s->tx_mask = 0;
}

static void leave(world *w, unsigned me)
{
    model_station *s = &w->st[me];
    unsigned i;
    router_drop(w->r, s->number);
    for (i = 0; i < MAX_ST; i++) {
        T_ASSERT(!s->told[i]);
        T_ASSERT(!w->st[i].told[me]);
    }
    s->used = 0;
    s->tx = s->tx_mask = 0;
    model_forget(w, me, UINT32_MAX);
}

static void event(world *w)
{
    unsigned me = pick(w->n), what = pick(12), i;
    model_station *s = &w->st[me];
    if (!s->used) {
        create(w, me, pick(3) == 0);
        return;
    }
    if (what < 4) {
        if (s->tx)
            unkey(w, me);
        else
            key(w, me);
    } else if (what < 8) {
        router_radio a[ROUTER_RADIOS];
        unsigned n = random_radios(s, a);
        if (pick(2) && s->nradio) { /* only one of them */
            memcpy(a, s->radio, sizeof a);
            n = s->nradio;
            a[pick(n)].freq_khz = FREQ[pick(sizeof FREQ / sizeof FREQ[0])];
        }
        (void)tune(w, me, a, n);
    } else if (what < 10 && s->nsite) {
        radio_pos site[ROUTER_SITES];
        unsigned n = 1u + pick(8);
        for (i = 0; i < n; i++)
            site[i] = i < s->nsite && pick(2) ? s->site[i] : somewhere(1);
        if (router_set_sites(w->r, s->number, site, n) == 0) {
            memcpy(s->site, site, sizeof site);
            s->nsite = n;
        }
    } else if (what == 10) {
        leave(w, me);
    } else {
        s->has_pos = pick(8) != 0;
        s->pos = somewhere(s->nsite != 0);
        router_moved(w->r, s->number);
    }
}

/* No faster than 1,000 m/s, no steeper than 100 m/s. */
static void fly(world *w, double seconds)
{
    unsigned i;
    for (i = 0; i < w->n; i++) {
        model_station *s = &w->st[i];
        double d = 700.0 * seconds / 6371000.0 / (2.0 * 3.14159265358979) * 4294967296.0;
        double c = fabs(sin((double)s->pos.lat / DEG * 3.14159265358979 / 180.0));
        int64_t lat = (int64_t)s->pos.lat + (int64_t)(d * (2.0 * uniform() - 1.0));
        if (!s->used || s->nsite || pick(3) == 0)
            continue;
        if (lat < 0 || lat > 0x80000000ll)
            continue;
        s->pos.lat = (uint32_t)lat;
        if (c > 0.02)
            s->pos.lon += (uint32_t)(int64_t)(d / c * (2.0 * uniform() - 1.0));
        s->pos.alt_cm += (int32_t)(9000.0 * seconds * (2.0 * uniform() - 1.0));
        if (s->pos.alt_cm < -5000)
            s->pos.alt_cm = 0;
    }
}

static void ticks(world *w, unsigned n, size_t budget)
{
    while (n-- > 0) {
        w->now += 100;
        T_ASSERT(router_tick(w->r, w->now, budget) <= budget);
    }
}

static void check_stats(world *w)
{
    router_stats st;
    unsigned i, stations = 0, radios = 0, tx = 0;
    size_t n, sum = 0;
    router_get_stats(w->r, &st);
    for (i = 0; i < w->n; i++) {
        if (!w->st[i].used)
            continue;
        stations++;
        radios += w->st[i].nradio;
        if (w->st[i].tx) {
            tx++;
            (void)router_tx_listeners(w->r, w->st[i].tx, &n);
            sum += n;
        }
    }
    T_EQ_INT(st.stations, stations);
    T_EQ_INT(st.radios, radios);
    T_EQ_INT(st.transmissions, tx);
    T_EQ_INT(st.listeners, sum);
}

static void test_random(const terrain *t, unsigned seeds)
{
    static world w;
    unsigned seed, step, k;
    size_t most = 0;
    for (seed = 1; seed <= seeds; seed++) {
        rng = 0x9e3779b97f4a7c15u * seed;
        g_lat = seed % 7u == 3u ? 88.0 : 50.0;
        g_lon = seed % 7u == 5u ? 180.0 : 5.0;
        world_open(&w, seed % 2u ? t : NULL, 8u + pick(MAX_ST - 7u));
        if (w.r == NULL)
            return;
        router_set_scalar(w.r, seed % 3u == 0);
        if (seed % 4u == 1u) {
            w.env.unix_s = 1766000000 + (int64_t)pick(86400);
            w.env.ssn = 100.0f;
            w.have_env = 1;
            router_set_env(w.r, &w.env);
        }
        for (step = 0; step < w.n; step++)
            create(&w, step, pick(4) == 0);
        (void)router_tick(w.r, w.now, PLENTY);
        for (step = 0; step < 40 && !w.bad; step++) {
            for (k = pick(6); k > 0 && !w.bad; k--) {
                event(&w);
                /* What it does to others comes with the next tick, of the same moment. */
                (void)router_tick(w.r, w.now, PLENTY);
                compare_all(&w, "event");
            }
            fly(&w, 1.3);
            w.now += 300; /* positions are asked for again */
            ticks(&w, 10, PLENTY);
            compare_all(&w, "flight");
            check_stats(&w);
        }
        for (k = 0; k < w.n; k++)
            if (w.st[k].used && w.st[k].tx) {
                size_t n;
                (void)router_tx_listeners(w.r, w.st[k].tx, &n);
                most = n > most ? n : most;
            }
        router_free(w.r);
        if (w.bad) {
            fprintf(stderr, "  seed %u, step %u\n", seed, step);
            return;
        }
    }
    T_ASSERT(most > 10);
}

/* Every listener that any state of the squelches allows, and none that none
 * does: for lists made while things went on. */
static void compare_loosely(world *w)
{
    static hearing shut[MAX_ST], open[MAX_ST];
    static const uint32_t none[MAX_ST];
    static uint32_t all[MAX_ST];
    unsigned i, k;
    memset(all, 0xff, sizeof all);
    for (i = 0; i < w->n; i++) {
        const router_listener *l;
        size_t n, j;
        int seen[MAX_ST] = {0};
        if (!w->st[i].used || !w->st[i].tx)
            continue;
        model_hear(w, i, none, none, shut);
        model_hear(w, i, all, all, open);
        l = router_tx_listeners(w->r, w->st[i].tx, &n);
        for (j = 0; j < n; j++) {
            k = (unsigned)((const model_station *)l[j].user - w->st);
            T_ASSERT(open[k].open != 0);
            T_EQ_INT(l[j].station, w->st[k].number);
            seen[k] = 1;
        }
        for (k = 0; k < w->n; k++) {
            T_ASSERT(seen[k] || shut[k].open == 0);
            T_EQ_INT(w->st[i].told[k], seen[k]);
        }
    }
}

/* Small budgets, no waiting, irregular ticks: lists may lag, but never hold
 * someone who left, and in the end they are right. */
static void test_chaos(const terrain *t)
{
    static world w;
    unsigned seed, step, k;
    for (seed = 1; seed <= 12; seed++) {
        rng = 0xd1342543de82ef95u * seed;
        g_lat = 50.0;
        g_lon = 5.0;
        world_open(&w, t, MAX_ST);
        for (step = 0; step < 400; step++) {
            size_t budget = 1u + pick(1u << pick(8));
            event(&w);
            if (pick(3) == 0) {
                w.now += pick(400);
                T_ASSERT(router_tick(w.r, w.now, budget) <= budget);
            }
            if (step % 16u == 0)
                check_stats(&w);
            for (k = 0; k < w.n; k++) {
                const router_listener *l;
                size_t n, i;
                if (!w.st[k].used || !w.st[k].tx)
                    continue;
                l = router_tx_listeners(w.r, w.st[k].tx, &n);
                for (i = 0; i < n; i++)
                    T_ASSERT(((const model_station *)l[i].user)->used &&
                             ((const model_station *)l[i].user)->number == l[i].station);
            }
        }
        ticks(&w, 45, PLENTY);
        compare_loosely(&w);
        router_free(w.r);
    }
}

/* ---- each rule by itself ----------------------------------------------------------- */

static router_radio tuned(uint32_t khz, uint8_t index, uint8_t flags, uint8_t group)
{
    router_radio a;
    memset(&a, 0, sizeof a);
    a.freq_khz = khz;
    a.index = index;
    a.flags = flags;
    a.group = group;
    return a;
}

/* An aircraft with one radio, or two. */
static void plane(world *w, unsigned me, radio_pos p, uint32_t khz, uint32_t khz2, uint8_t group)
{
    model_station *s = &w->st[me];
    router_radio a[2];
    memset(s, 0, sizeof *s);
    s->used = 1;
    s->has_pos = 1;
    s->pos = p;
    s->number = router_station(w->r, s);
    a[0] = tuned(khz, 0, 3, group);
    a[1] = tuned(khz2, 1, 3, group);
    T_EQ_INT(router_set_radios(w->r, s->number, a, khz2 ? 2 : 1), 0);
    memcpy(s->radio, a, sizeof a);
    s->nradio = khz2 ? 2 : 1;
}

static uint32_t talk(world *w, unsigned me, uint32_t mask)
{
    model_station *s = &w->st[me];
    router_on_change(w->r, NULL, NULL);
    s->tx = router_tx_begin(w->r, s->number, mask, w->now);
    return s->tx;
}

static const router_listener *heard_by(world *w, uint32_t tx, unsigned me)
{
    size_t n, i;
    const router_listener *l = router_tx_listeners(w->r, tx, &n);
    for (i = 0; i < n; i++)
        if (l[i].user == &w->st[me])
            return &l[i];
    return NULL;
}

static size_t listeners(world *w, uint32_t tx)
{
    size_t n;
    (void)router_tx_listeners(w->r, tx, &n);
    return n;
}

static void test_channels(void)
{
    /* The airband: 25 kHz names in three forms, 8.33 names by themselves. */
    T_EQ_INT(router_channel(118000), 118000);
    T_EQ_INT(router_channel(118005), 118000);
    T_EQ_INT(router_channel(118010), 118010);
    T_EQ_INT(router_channel(118015), 118015);
    T_EQ_INT(router_channel(118020), 118025);
    T_EQ_INT(router_channel(118025), 118025);
    T_EQ_INT(router_channel(118030), 118025);
    T_EQ_INT(router_channel(118035), 118035);
    T_EQ_INT(router_channel(118040), 118040);
    T_EQ_INT(router_channel(118050), 118050);
    T_EQ_INT(router_channel(118055), 118050);
    T_EQ_INT(router_channel(118070), 118075);
    T_EQ_INT(router_channel(118080), 118075);
    T_EQ_INT(router_channel(136980), 136975);
    T_EQ_INT(router_channel(136990), 136990);
    T_EQ_INT(router_channel(117975), 117975);
    /* Everywhere else a number is a channel. */
    T_EQ_INT(router_channel(8870), 8870);
    T_EQ_INT(router_channel(8880), 8880);
    T_EQ_INT(router_channel(5520), 5520);
    T_EQ_INT(router_channel(5505), 5505);
    T_EQ_INT(router_channel(108005), 108005);
    T_EQ_INT(router_channel(117970), 117970);
    T_EQ_INT(router_channel(137005), 137005);
    T_EQ_INT(router_channel(243020), 243020);
    {
        static world w;
        uint32_t tx;
        world_open(&w, NULL, 6);
        plane(&w, 0, at(50, 5, 3000, 0), 118020, 8870, 0);
        plane(&w, 1, at(50.1, 5, 3000, 0), 118025, 0, 0);
        plane(&w, 2, at(50.1, 5, 3000, 0), 118030, 0, 0);
        plane(&w, 3, at(50.1, 5, 3000, 0), 118035, 0, 0);
        plane(&w, 4, at(50.1, 5, 3000, 0), 8880, 0, 0);
        plane(&w, 5, at(50.1, 5, 3000, 0), 8870, 0, 0);
        tx = talk(&w, 0, 1);
        T_ASSERT(heard_by(&w, tx, 1) && heard_by(&w, tx, 2));
        T_EQ_INT(listeners(&w, tx), 2);
        router_tx_end(w.r, tx);
        tx = talk(&w, 0, 2);
        T_ASSERT(heard_by(&w, tx, 5) != NULL);
        T_EQ_INT(listeners(&w, tx), 1);
        router_free(w.r);
    }
}

/* Where along a meridian the SNR falls to a value. */
static double where(const world *w, radio_pos from, double alt_ft, uint32_t khz, float snr)
{
    double lo = 0.0, hi = 20.0;
    double lat0 = (double)from.lat / DEG - 90.0, lon = (double)from.lon / DEG;
    int i;
    for (i = 0; i < 50; i++) {
        double mid = (lo + hi) / 2.0;
        radio_pos p = at(lat0 + mid, lon, alt_ft, 0);
        radio_link k;
        radio_path(w->t, NULL, &from, &p, khz * 1000u, &k);
        if (k.snr_db >= snr)
            lo = mid;
        else
            hi = mid;
    }
    return lo;
}

static void test_squelch(void)
{
    static world w;
    double near6, at5, at3;
    uint32_t tx;
    world_open(&w, NULL, 4);
    w.st[0].pos = at(40, 5, 35000, 0);
    near6 = where(&w, w.st[0].pos, 35000, 122800, 6.1f);
    at5 = where(&w, w.st[0].pos, 35000, 122800, 5.0f);
    at3 = where(&w, w.st[0].pos, 35000, 122800, 3.9f);
    T_ASSERT(near6 > 5.0 && near6 < at5 && at5 < at3); /* over 300 NM */
    plane(&w, 0, at(40, 5, 35000, 0), 122800, 0, 0);
    plane(&w, 1, at(40 + near6, 5, 35000, 0), 122800, 0, 0);
    plane(&w, 2, at(40 + at5, 5, 35000, 0), 122800, 0, 0);
    tx = talk(&w, 0, 1);
    T_ASSERT(heard_by(&w, tx, 1) != NULL);
    T_ASSERT(heard_by(&w, tx, 2) == NULL); /* not enough to open the squelch */
    w.st[1].pos = at(40 + at5, 5, 35000, 0);
    w.now += 300;
    ticks(&w, 10, PLENTY);
    T_ASSERT(heard_by(&w, tx, 1) != NULL); /* enough to keep it open */
    T_ASSERT(heard_by(&w, tx, 1) && heard_by(&w, tx, 1)->quality == RADIO_Q_EDGE);
    T_ASSERT(heard_by(&w, tx, 2) == NULL);
    w.st[1].pos = at(40 + at3, 5, 35000, 0);
    w.now += 300;
    ticks(&w, 10, PLENTY);
    T_ASSERT(heard_by(&w, tx, 1) == NULL);
    w.st[1].pos = at(40 + at5, 5, 35000, 0);
    w.now += 300;
    ticks(&w, 10, PLENTY);
    T_ASSERT(heard_by(&w, tx, 1) == NULL); /* closed: it takes the higher value again */
    router_free(w.r);
}

static void test_tuning(void)
{
    static world w;
    router_radio a[3];
    uint32_t tx, tx2;
    world_open(&w, NULL, 6);
    plane(&w, 0, at(50, 5, 3000, 0), 122800, 118000, 0);
    plane(&w, 1, at(50.1, 5, 3000, 0), 122800, 118000, 0);
    plane(&w, 2, at(50.2, 5, 3000, 0), 121500, 0, 0);
    tx = talk(&w, 0, 1);
    T_ASSERT(tx != 0 && heard_by(&w, tx, 1) && !heard_by(&w, tx, 2) && !heard_by(&w, tx, 0));
    T_EQ_INT(talk(&w, 0, 2), 0); /* one at a time */
    /* In and out at once, without a tick. */
    a[0] = tuned(122800, 0, 3, 0);
    T_EQ_INT(router_set_radios(w.r, w.st[2].number, a, 1), 0);
    T_ASSERT(heard_by(&w, tx, 2) != NULL);
    a[0] = tuned(122805, 0, 3, 0); /* the same channel by another name */
    T_EQ_INT(router_set_radios(w.r, w.st[2].number, a, 1), 0);
    T_ASSERT(heard_by(&w, tx, 2) != NULL);
    a[0] = tuned(122800, 0, ROUTER_TX, 0); /* receiver off */
    T_EQ_INT(router_set_radios(w.r, w.st[2].number, a, 1), 0);
    T_ASSERT(heard_by(&w, tx, 2) == NULL);
    a[0] = tuned(0, 0, 3, 0);
    T_EQ_INT(router_set_radios(w.r, w.st[2].number, a, 1), 0);
    T_EQ_INT(talk(&w, 2, 1), 0); /* switched off */
    a[0] = tuned(122800, 7, ROUTER_RX, 0);
    a[1] = tuned(122800, 9, ROUTER_RX, 0);
    T_EQ_INT(router_set_radios(w.r, w.st[2].number, a, 2), 0);
    T_ASSERT(heard_by(&w, tx, 2) && heard_by(&w, tx, 2)->n == 2 && heard_by(&w, tx, 2)->heard[0].radio == 7);
    T_EQ_INT(listeners(&w, tx), 2); /* once, however many radios */
    T_EQ_INT(talk(&w, 2, UINT32_MAX), 0); /* may only listen */
    /* Half duplex, radio by radio. */
    router_tx_end(w.r, tx);
    tx = talk(&w, 0, 3);
    T_ASSERT(heard_by(&w, tx, 1) && heard_by(&w, tx, 1)->n == 2);
    tx2 = talk(&w, 1, 1);
    T_ASSERT(heard_by(&w, tx, 1) && heard_by(&w, tx, 1)->n == 1 && heard_by(&w, tx, 1)->heard[0].radio == 1);
    T_ASSERT(heard_by(&w, tx2, 0) == NULL); /* transmits on both */
    router_tx_end(w.r, tx);
    T_ASSERT(heard_by(&w, tx2, 0) != NULL); /* and hears again at once */
    router_tx_end(w.r, tx2);
    /* The radio that transmits is retuned: off the air, but the transmission stays. */
    tx = talk(&w, 0, 1);
    a[0] = tuned(121500, 0, 3, 0);
    T_EQ_INT(router_set_radios(w.r, w.st[0].number, a, 1), 0);
    ticks(&w, 1, PLENTY);
    T_EQ_INT(listeners(&w, tx), 0);
    T_EQ_INT(talk(&w, 0, 1), 0);
    router_tx_end(w.r, tx);
    T_ASSERT(talk(&w, 0, 1) != 0);
    /* No place: neither hears nor is heard. */
    w.st[1].has_pos = 0;
    router_moved(w.r, w.st[1].number);
    tx = talk(&w, 1, 1);
    T_ASSERT(tx != 0);
    T_EQ_INT(listeners(&w, tx), 0);
    router_tx_end(w.r, tx);
    w.st[1].has_pos = 1;
    router_moved(w.r, w.st[1].number);
    router_free(w.r);
}

static void test_coupling(void)
{
    static world w;
    const router_listener *l;
    uint32_t tx;
    uint8_t direct, second;
    radio_link k;
    /* 0 talks on 122.8; 1 couples it with 118.0; 2 listens there, 3 beyond
     * another coupling of 118.0 with 121.5; 4 hears both ways. */
    world_open(&w, NULL, 6);
    plane(&w, 0, at(50, 5, 1000, 0), 122800, 0, 0);
    plane(&w, 1, at(50.8, 5, 3000, 0), 122800, 118000, 1);
    plane(&w, 2, at(51.6, 5, 1000, 0), 118000, 0, 0);
    plane(&w, 3, at(52.0, 5, 3000, 0), 118000, 121500, 1);
    plane(&w, 4, at(50.7, 5, 1000, 0), 122800, 118000, 0);
    plane(&w, 5, at(52.0, 5.1, 3000, 0), 121500, 0, 0);
    tx = talk(&w, 0, 1);
    radio_path(NULL, NULL, &w.st[0].pos, &w.st[1].pos, 122800000, &k);
    direct = radio_quality(k.snr_db, 0);
    radio_path(NULL, NULL, &w.st[1].pos, &w.st[2].pos, 118000000, &k);
    second = radio_quality(k.snr_db, 0);
    l = heard_by(&w, tx, 1);
    T_ASSERT(l && !l->coupled && l->n == 1 && l->heard[0].radio == 0 && l->quality == direct);
    l = heard_by(&w, tx, 2);
    T_ASSERT(l && l->coupled && l->n == 1 && l->quality == radio_quality_relay(direct, second));
    l = heard_by(&w, tx, 3);
    T_ASSERT(l && l->coupled && l->n == 1 && l->heard[0].radio == 0);
    T_ASSERT(heard_by(&w, tx, 5) == NULL); /* coupled once, not twice */
    T_ASSERT(heard_by(&w, tx, 0) == NULL);
    l = heard_by(&w, tx, 4);
    T_ASSERT(l && !l->coupled && l->n == 2); /* on both radios, one entry */
    T_EQ_INT(listeners(&w, tx), 4);
    /* The coupling station keys itself on that radio: it hears nothing, so nothing goes on. */
    {
        uint32_t own = talk(&w, 1, 1);
        (void)router_tick(w.r, w.now, PLENTY);
        T_ASSERT(heard_by(&w, tx, 1) == NULL && heard_by(&w, tx, 2) == NULL);
        T_ASSERT(heard_by(&w, tx, 4) && heard_by(&w, tx, 4)->n == 1);
        router_tx_end(w.r, own);
        (void)router_tick(w.r, w.now, PLENTY);
        T_ASSERT(heard_by(&w, tx, 1) && heard_by(&w, tx, 2) && heard_by(&w, tx, 2)->coupled);
    }
    /* Uncoupled, and coupled again. */
    {
        router_radio a[2];
        a[0] = tuned(122800, 0, 3, 0);
        a[1] = tuned(118000, 1, 3, 0);
        T_EQ_INT(router_set_radios(w.r, w.st[1].number, a, 2), 0);
        (void)router_tick(w.r, w.now, PLENTY);
        T_ASSERT(heard_by(&w, tx, 1) && !heard_by(&w, tx, 2));
        a[0].group = a[1].group = 3;
        T_EQ_INT(router_set_radios(w.r, w.st[1].number, a, 2), 0);
        (void)router_tick(w.r, w.now, PLENTY);
        T_ASSERT(heard_by(&w, tx, 2) != NULL);
        a[1].flags = ROUTER_RX; /* cannot send it on */
        T_EQ_INT(router_set_radios(w.r, w.st[1].number, a, 2), 0);
        (void)router_tick(w.r, w.now, PLENTY);
        T_ASSERT(!heard_by(&w, tx, 2));
        a[1].flags = 3;
        a[1].freq_khz = 122800; /* never back out where it came in */
        T_EQ_INT(router_set_radios(w.r, w.st[1].number, a, 2), 0);
        (void)router_tick(w.r, w.now, PLENTY);
        T_ASSERT(heard_by(&w, tx, 1) && !heard_by(&w, tx, 1)->coupled && !heard_by(&w, tx, 2));
        a[1].freq_khz = 118000;
        T_EQ_INT(router_set_radios(w.r, w.st[1].number, a, 2), 0);
        (void)router_tick(w.r, w.now, PLENTY);
        T_ASSERT(heard_by(&w, tx, 2) != NULL);
    }
    /* Relayed is never better than received: true of the quality at least. */
    {
        unsigned a, b;
        int ok = 1;
        for (a = RADIO_Q_EDGE; a < 256; a++)
            for (b = RADIO_Q_EDGE; b < 256; b++) {
                uint8_t q = radio_quality_relay((uint8_t)a, (uint8_t)b);
                ok &= q <= a && q <= b && q >= RADIO_Q_EDGE;
            }
        T_ASSERT(ok);
    }
    router_drop(w.r, w.st[1].number);
    (void)router_tick(w.r, w.now, PLENTY);
    T_ASSERT(!heard_by(&w, tx, 2) && !heard_by(&w, tx, 3) && heard_by(&w, tx, 4));
    T_EQ_INT(listeners(&w, tx), 1);
    router_free(w.r);
}

static void test_sites(void)
{
    static world w;
    radio_pos site[ROUTER_SITES];
    router_radio a;
    const router_listener *l;
    router_stats before, after;
    uint32_t c, tx;
    unsigned i;
    world_open(&w, NULL, 4);
    plane(&w, 0, at(50, 5, 5000, 0), 120000, 0, 0);
    plane(&w, 1, at(50, 40, 5000, 0), 120000, 0, 0);
    c = router_station(w.r, &w.st[2]);
    for (i = 0; i < ROUTER_SITES; i++)
        site[i] = at(50.0 + 0.1 * (i % 8), 5.0 + 0.1 * (i / 8), 100, 0);
    a = tuned(120000, 4, 3, 0);
    a.nsites = ROUTER_SITES;
    for (i = 0; i < ROUTER_SITES; i++)
        a.site[i] = (uint8_t)i;
    T_EQ_INT(router_set_radios(w.r, c, &a, 1), 0); /* before it has any */
    tx = talk(&w, 0, 1);
    T_EQ_INT(listeners(&w, tx), 0);
    router_get_stats(w.r, &before);
    T_EQ_INT(router_set_sites(w.r, c, site, ROUTER_SITES), 0);
    router_get_stats(w.r, &after);
    l = heard_by(&w, tx, 2);
    T_ASSERT(l && l->heard[0].radio == 4 && l->quality == RADIO_Q_CLEAN);
    T_EQ_INT(after.paths - before.paths, 1); /* the nearest is clean: no need for the others */
    router_tx_end(w.r, tx);
    tx = router_tx_begin(w.r, c, 1u << 4, w.now);
    T_ASSERT(heard_by(&w, tx, 0) && !heard_by(&w, tx, 1));
    /* A site a world away: the ball is wide, the pairs decide. */
    site[63] = at(50, 40.2, 100, 0);
    T_EQ_INT(router_set_sites(w.r, c, site, ROUTER_SITES), 0);
    (void)router_tick(w.r, w.now, PLENTY);
    T_ASSERT(heard_by(&w, tx, 0) && heard_by(&w, tx, 1));
    T_EQ_INT(router_set_sites(w.r, c, NULL, 0), 0);
    (void)router_tick(w.r, w.now, PLENTY);
    T_EQ_INT(listeners(&w, tx), 0);
    router_free(w.r);
}

/* A coupling station receives where it is and sends from a site: the site
 * moves, and those behind it change at the next tick, not with the refresh. */
static void test_relay_site(void)
{
    static world w;
    radio_pos site = at(50, 5.2, 300, 1);
    router_radio a[2];
    uint32_t c, tx;
    world_open(&w, NULL, 4);
    plane(&w, 0, at(50, 5, 1000, 0), 122800, 0, 0);
    plane(&w, 1, at(50, 5.3, 1000, 0), 118000, 0, 0);
    w.st[2].pos = at(50.1, 5, 300, 1);
    w.st[2].has_pos = 1;
    c = router_station(w.r, &w.st[2]);
    a[0] = tuned(122800, 0, 3, 1);
    a[1] = tuned(118000, 1, 3, 1);
    a[1].nsites = 1;
    T_EQ_INT(router_set_sites(w.r, c, &site, 1), 0);
    T_EQ_INT(router_set_radios(w.r, c, a, 2), 0);
    tx = talk(&w, 0, 1);
    T_ASSERT(heard_by(&w, tx, 2) && heard_by(&w, tx, 1) && heard_by(&w, tx, 1)->coupled);
    site = at(20, 5.2, 300, 1);
    T_EQ_INT(router_set_sites(w.r, c, &site, 1), 0);
    (void)router_tick(w.r, w.now, PLENTY);
    T_ASSERT(heard_by(&w, tx, 2) && !heard_by(&w, tx, 1));
    router_free(w.r);
}

/* A coupling station's own transmission ends while a pass is interrupted: the
 * pass goes on with what it is now, not with what it was. */
static void test_interrupted(void)
{
    static world w;
    router_radio a[3];
    router_stats s0, s1;
    uint32_t tx, own;
    unsigned i;
    world_open(&w, NULL, MAX_ST);
    plane(&w, 0, at(50, 5, 5000, 0), 122800, 0, 0);
    for (i = 2; i < 40; i++)
        plane(&w, i, at(50 + 0.01 * i, 5, 5000, 0), 122800, 0, 0);
    plane(&w, 1, at(51.5, 5, 5000, 0), 122800, 0, 0); /* the farthest */
    a[0] = tuned(118500, 0, 3, 1);
    a[1] = tuned(118000, 1, 3, 1);
    a[2] = tuned(122800, 2, 3, 0);
    T_EQ_INT(router_set_radios(w.r, w.st[1].number, a, 3), 0);
    tx = talk(&w, 0, 1);
    own = talk(&w, 1, 1u << 2);
    T_ASSERT(tx && own && heard_by(&w, tx, 1) == NULL);
    w.now += 1500;
    router_get_stats(w.r, &s0);
    for (i = 0; i < 4; i++)
        T_EQ_INT(router_tick(w.r, w.now, 5), 5);
    router_get_stats(w.r, &s1);
    T_EQ_INT(s1.refreshes, s0.refreshes); /* neither has got to its end */
    router_tx_end(w.r, own);
    T_ASSERT(heard_by(&w, tx, 1) != NULL);
    (void)router_tick(w.r, w.now, PLENTY);
    router_get_stats(w.r, &s1);
    T_EQ_INT(s1.refreshes, s0.refreshes + 1);
    T_ASSERT(heard_by(&w, tx, 1) != NULL);
    T_EQ_INT(listeners(&w, tx), 39);
    router_free(w.r);
}

/* Nobody says that an aircraft is elsewhere: the sweep finds it, and before
 * that nobody asks oftener than need be. */
static void test_sweep(void)
{
    static world w;
    uint32_t tx;
    unsigned i;
    world_open(&w, NULL, 3);
    plane(&w, 0, at(50, 5, 3000, 0), 122800, 0, 0);
    plane(&w, 1, at(20, 5, 3000, 0), 122800, 0, 0);
    ticks(&w, 1, PLENTY);
    tx = talk(&w, 0, 1);
    T_EQ_INT(listeners(&w, tx), 0);
    w.st[1].pos = at(50.2, 5, 3000, 0);
    ticks(&w, (ROUTER_SWEEP_MS + ROUTER_REFRESH_MS) / 100 + 1, PLENTY);
    T_ASSERT(heard_by(&w, tx, 1) != NULL);
    w.asked = 0;
    for (i = 0; i < 1000; i++) {
        w.now += 10;
        (void)router_tick(w.r, w.now, PLENTY);
    }
    T_ASSERT(w.asked >= 20 && w.asked <= 80);
    router_free(w.r);
}

static void test_limits(void)
{
    static world w;
    router_radio a[ROUTER_RADIOS + 1];
    radio_pos site[ROUTER_SITES + 1];
    router_stats st;
    uint32_t tx, i;
    size_t n;
    world_open(&w, NULL, 2);
    plane(&w, 0, at(50, 5, 3000, 0), 122800, 0, 0);
    plane(&w, 1, at(50.1, 5, 3000, 0), 122800, 0, 0);
    tx = talk(&w, 0, 1);
    memset(site, 0, sizeof site);
    for (i = 0; i <= ROUTER_RADIOS; i++)
        a[i] = tuned(118000 + 100 * i, (uint8_t)(i % 32u), 3, 0);
    T_EQ_INT(router_set_radios(w.r, w.st[1].number, a, ROUTER_RADIOS + 1), -1);
    a[1].index = 0;
    T_EQ_INT(router_set_radios(w.r, w.st[1].number, a, 2), -1); /* twice the same */
    a[1].index = 32;
    T_EQ_INT(router_set_radios(w.r, w.st[1].number, a, 2), -1);
    a[1].index = 1;
    a[1].nsites = ROUTER_SITES + 1;
    T_EQ_INT(router_set_radios(w.r, w.st[1].number, a, 2), -1);
    a[1].nsites = 1;
    a[1].site[0] = ROUTER_SITES;
    T_EQ_INT(router_set_radios(w.r, w.st[1].number, a, 2), -1);
    a[1].nsites = 0;
    a[1].freq_khz = 4000001;
    T_EQ_INT(router_set_radios(w.r, w.st[1].number, a, 2), -1);
    T_EQ_INT(router_set_sites(w.r, w.st[1].number, site, ROUTER_SITES + 1), -1);
    T_ASSERT(heard_by(&w, tx, 1) != NULL); /* nothing changed */
    router_get_stats(w.r, &st);
    T_EQ_INT(st.radios, 2);
    a[1].freq_khz = 118100;
    T_EQ_INT(router_set_radios(w.r, w.st[1].number, a, ROUTER_RADIOS), 0);
    T_EQ_INT(router_set_radios(w.r, w.st[1].number, NULL, 0), 0);
    router_get_stats(w.r, &st);
    T_EQ_INT(st.radios, 1);
    T_EQ_INT(st.channels, 1);
    T_ASSERT(router_tx_listeners(w.r, 0, &n) == NULL && n == 0);
    T_ASSERT(router_tx_listeners(w.r, 70000, &n) == NULL && n == 0);
    router_tx_end(w.r, 70000);
    router_tx_end(w.r, tx + 1);
    router_free(w.r);
    router_free(NULL);
}

/* A dropped station's number means nothing, also when its slot is in use again. */
static void test_numbers(void)
{
    static world w;
    static uint32_t last[65536];
    router_radio a = tuned(122800, 0, 3, 0);
    radio_pos site = at(50, 5, 100, 1);
    router_stats st;
    uint32_t old, i, n, dup = 0;
    world_open(&w, NULL, 4);
    plane(&w, 0, at(50, 5, 3000, 0), 122800, 0, 0);
    plane(&w, 1, at(50.1, 5, 3000, 0), 122800, 0, 0);
    old = w.st[1].number;
    T_ASSERT(old != 0);
    (void)talk(&w, 0, 1);
    router_drop(w.r, old);
    T_EQ_INT(listeners(&w, w.st[0].tx), 0);
    for (i = 0; i < 3000; i++) { /* the slot is taken several times over */
        n = router_station(w.r, &w.st[2]);
        T_ASSERT(n != ROUTER_NONE && n != 0);
        dup += n == old;
        T_EQ_INT(router_set_radios(w.r, n, &a, 1), 0);
        router_drop(w.r, n);
    }
    T_EQ_INT(dup, 0);
    w.st[2].number = router_station(w.r, &w.st[2]);
    T_EQ_INT(router_set_radios(w.r, old, &a, 1), -1);
    T_EQ_INT(router_set_sites(w.r, old, &site, 1), -1);
    T_EQ_INT(router_tx_begin(w.r, old, 1, w.now), 0);
    router_moved(w.r, old);
    router_drop(w.r, old);
    router_drop(w.r, ROUTER_NONE);
    router_drop(w.r, 0);
    router_get_stats(w.r, &st);
    T_EQ_INT(st.stations, 2);
    T_ASSERT(st.memory < 1u << 20);
    /* Numbers of transmissions go round, past those in use. */
    plane(&w, 3, at(50.1, 5, 3000, 0), 118000, 0, 0);
    for (i = 1; i <= 140000; i++) {
        uint32_t tx = router_tx_begin(w.r, w.st[3].number, 1, w.now);
        if (tx == 0 || tx > 65535 || tx == w.st[0].tx || (last[tx] && i - last[tx] < 65000))
            dup++;
        last[tx & 65535u] = i;
        router_tx_end(w.r, tx);
    }
    T_EQ_INT(dup, 0);
    router_free(w.r);
}

/* A crowd: how much at a time, in what order, and how often. */
#define CROWD 3000

typedef struct {
    radio_pos pos;
    uint32_t number;
} person;

static int crowd_pos(void *ctx, void *user, radio_pos *out)
{
    (void)ctx;
    *out = ((const person *)user)->pos;
    return 0;
}

static void test_budget(void)
{
    static person p[CROWD];
    router_radio a = tuned(122800, 0, 3, 0);
    radio_router *r = router_new(NULL, crowd_pos, NULL), *plain = router_new(NULL, crowd_pos, NULL);
    router_stats s0, s1;
    const router_listener *l, *m;
    uint32_t tx, tx2, now = 5000, plain_tx;
    size_t n, i, all, far = 0, k;
    unsigned step;
    double reach = 0.0, first = 1e9;
    rng = 77;
    router_set_scalar(plain, 1);
    for (i = 0; i < CROWD; i++) {
        p[i].pos = at(50 + 4 * (2 * uniform() - 1), 5 + 6 * (2 * uniform() - 1), 30000 + 10000 * uniform(), 0);
        p[i].number = router_station(r, &p[i]);
        T_EQ_INT(router_set_radios(r, p[i].number, &a, 1), 0);
        T_EQ_INT(router_station(plain, &p[i]), p[i].number);
        T_EQ_INT(router_set_radios(plain, p[i].number, &a, 1), 0);
    }
    p[0].pos = at(50, 5, 35000, 0);
    router_moved(r, p[0].number);
    router_moved(plain, p[0].number);
    /* At once: the nearest. */
    router_get_stats(r, &s0);
    tx = router_tx_begin(r, p[0].number, 1, now);
    router_get_stats(r, &s1);
    T_EQ_INT(s1.paths - s0.paths, ROUTER_BEGIN_PATHS);
    T_EQ_INT(s1.incomplete, 1);
    l = router_tx_listeners(r, tx, &n);
    T_EQ_INT(n, ROUTER_BEGIN_PATHS);
    for (i = 0; i < n; i++) {
        const person *q = l[i].user;
        double y = ((double)q->pos.lat - (double)p[0].pos.lat) / DEG;
        double x = ((double)q->pos.lon - (double)p[0].pos.lon) / DEG * 0.64;
        reach = fmax(reach, sqrt(x * x + y * y));
    }
    for (i = 1; i < CROWD; i++) {
        double y = ((double)p[i].pos.lat - (double)p[0].pos.lat) / DEG;
        double x = ((double)p[i].pos.lon - (double)p[0].pos.lon) / DEG * 0.64;
        for (k = 0; k < n && l[k].user != &p[i]; k++)
            ;
        if (k == n)
            first = fmin(first, sqrt(x * x + y * y));
    }
    T_ASSERT(first > reach * 0.85);
    /* The rest as the ticks pay for it, never more. */
    for (step = 0; step < 100; step++) {
        size_t did = router_tick(r, now, 100);
        T_ASSERT(did <= 100);
        if (did == 0)
            break;
    }
    T_ASSERT(step > 20 && step < 30);
    (void)router_tx_listeners(r, tx, &all);
    T_EQ_INT(all, CROWD - 1); /* everybody at cruise within 300 NM */
    router_get_stats(r, &s1);
    T_EQ_INT(s1.incomplete + s1.overdue, 0);
    T_EQ_INT(s1.paths - s0.paths, CROWD - 1); /* each once */
    /* A refresh a second, no more. */
    for (i = 0; i < 50; i++) {
        now += 100;
        (void)router_tick(r, now, PLENTY);
    }
    router_get_stats(r, &s0);
    T_EQ_INT(s0.refreshes - s1.refreshes, 5);
    T_EQ_INT(s0.paths - s1.paths, 5 * (CROWD - 1));
    /* A new one goes before one that is due. */
    now += 1000;
    tx2 = router_tx_begin(r, p[1].number, 1, now);
    (void)router_tick(r, now, CROWD - ROUTER_BEGIN_PATHS);
    (void)router_tx_listeners(r, tx2, &n);
    T_ASSERT(n > CROWD * 9 / 10);
    router_get_stats(r, &s1);
    /* Starved, the old one still gets its turn. */
    now += 1100;
    (void)router_tick(r, now, 1);
    router_get_stats(r, &s0);
    T_EQ_INT(s0.overdue, 1);
    for (i = 0; i < 40; i++) {
        router_tx_end(r, tx2);
        tx2 = router_tx_begin(r, p[1].number, 1, now);
        (void)router_tick(r, now, 400);
        now += 33;
    }
    router_get_stats(r, &s0);
    T_ASSERT(s0.refreshes > s1.refreshes);
    router_tx_end(r, tx2);
    /* A budget of one gets there too. */
    (void)router_tick(r, now + 5000, 1);
    T_EQ_INT(router_tick(r, now + 5001, 0), 0);
    /* Vectors and plain C find the same. */
    plain_tx = router_tx_begin(plain, p[0].number, 1, now);
    (void)router_tick(plain, now, PLENTY);
    (void)router_tick(r, now + 5002, PLENTY);
    l = router_tx_listeners(r, tx, &n);
    m = router_tx_listeners(plain, plain_tx, &all);
    T_EQ_INT(n, all);
    for (i = 0; i < n; i++) {
        for (k = 0; k < all && m[k].user != l[i].user; k++)
            ;
        far += k == all || m[k].quality != l[i].quality;
    }
    T_EQ_INT(far, 0);
    router_free(r);
    router_free(plain);
}

/* router_next: when a list is due, for owners that tick in small slices. */
static void next_times(uint32_t t0)
{
    static person p[4];
    radio_router *r = router_new(NULL, crowd_pos, NULL);
    router_radio a = tuned(122800, 0, 3, 0);
    router_stats s0, s1;
    uint32_t tx, tx2;
    size_t i;
    T_EQ_INT(router_next(r, t0), ROUTER_REFRESH_MS); /* nobody transmits */
    for (i = 0; i < 4; i++) {
        p[i].pos = at(53.4, -6.2 + 0.1 * (double)i, 9000, 0);
        p[i].number = router_station(r, &p[i]);
        T_EQ_INT(router_set_radios(r, p[i].number, &a, 1), 0);
    }
    (void)router_tick(r, t0, PLENTY);
    T_EQ_INT(router_next(r, t0), ROUTER_REFRESH_MS);
    tx = router_tx_begin(r, p[0].number, 1, t0); /* a short list: whole at once */
    router_get_stats(r, &s0);
    T_EQ_INT(s0.incomplete, 0);
    T_EQ_INT(router_next(r, t0), 1000);
    T_EQ_INT(router_next(r, t0 + 1), 999);
    T_EQ_INT(router_next(r, t0 + 999), 1);
    T_EQ_INT(router_next(r, t0 + 1000), 0);
    T_EQ_INT(router_next(r, t0 + 1001), 0);
    T_EQ_INT(router_next(r, t0 + 600000), 0);
    T_EQ_INT(router_next(r, t0 - 500), ROUTER_REFRESH_MS); /* never more, even from a clock that is behind */
    /* A tick before the time does not move it. */
    (void)router_tick(r, t0 + 400, PLENTY);
    T_EQ_INT(router_next(r, t0 + 400), 600);
    /* The earliest of several, before and after its refresh. */
    a.freq_khz = 118000;
    T_EQ_INT(router_set_radios(r, p[1].number, &a, 1), 0);
    tx2 = router_tx_begin(r, p[1].number, 1, t0 + 700);
    T_EQ_INT(router_next(r, t0 + 700), 300);
    (void)router_tick(r, t0 + 1000, PLENTY);
    T_EQ_INT(router_next(r, t0 + 1000), 700);
    (void)router_tick(r, t0 + 1700, PLENTY);
    T_EQ_INT(router_next(r, t0 + 1700), 300);
    /* One that ends no longer counts. */
    router_tx_end(r, tx);
    T_EQ_INT(router_next(r, t0 + 1700), 1000);
    router_tx_end(r, tx2);
    T_EQ_INT(router_next(r, t0 + 9000), ROUTER_REFRESH_MS);
    /* Asking does nothing. */
    router_get_stats(r, &s0);
    for (i = 0; i < 5000; i++)
        (void)router_next(r, t0 + (uint32_t)i);
    router_get_stats(r, &s1);
    T_ASSERT(memcmp(&s0, &s1, sizeof s0) == 0);
    router_free(r);
}

/* Slices until the router says that nothing is left; how many. */
static unsigned finish(radio_router *r, uint32_t now, size_t slice)
{
    unsigned n = 0;
    while (router_next(r, now) == 0 && n < 1000) {
        T_ASSERT(router_tick(r, now, slice) <= slice);
        n++;
    }
    return n;
}

/* It is 0 for as long as a budget left some. */
static void next_left(void)
{
    enum { N = 2000 };
    static person p[N];
    radio_router *r = router_new(NULL, crowd_pos, NULL);
    router_radio a = tuned(122800, 0, 3, 0);
    router_stats st;
    uint32_t tx, tx2, now = 7000;
    unsigned n;
    size_t i, heard;
    rng = 5;
    for (i = 0; i < N; i++) {
        p[i].pos = at(53 + uniform(), -7 + uniform(), 30000, 0);
        p[i].number = router_station(r, &p[i]);
        T_EQ_INT(router_set_radios(r, p[i].number, &a, 1), 0);
    }
    /* A new list that is not whole. */
    tx = router_tx_begin(r, p[0].number, 1, now);
    router_get_stats(r, &st);
    T_EQ_INT(st.incomplete, 1);
    T_EQ_INT(router_next(r, now), 0);
    T_EQ_INT(router_tick(r, now, 0), 0);
    T_EQ_INT(router_next(r, now), 0);
    n = finish(r, now, 100);
    T_ASSERT(n >= (N - 1 - ROUTER_BEGIN_PATHS) / 100 && n <= (N - 1 - ROUTER_BEGIN_PATHS) / 100 + 2);
    router_get_stats(r, &st);
    T_EQ_INT(st.incomplete, 0);
    (void)router_tx_listeners(r, tx, &heard);
    T_EQ_INT(heard, N - 1);
    T_EQ_INT(router_next(r, now), 1000);
    /* A refresh that is interrupted, and a time that starts when it is done. */
    now += 1000;
    T_EQ_INT(router_tick(r, now, 100), 100);
    T_EQ_INT(router_next(r, now), 0);
    now += 30;
    n = finish(r, now, 100);
    T_ASSERT(n >= (N - 1) / 100 - 1 && n <= (N - 1) / 100 + 1);
    T_EQ_INT(router_next(r, now), 1000);
    /* It ends in the middle of one; another gets its place, and is new. */
    now += 1000;
    T_EQ_INT(router_tick(r, now, 100), 100);
    T_EQ_INT(router_next(r, now), 0);
    router_tx_end(r, tx);
    T_EQ_INT(router_next(r, now), ROUTER_REFRESH_MS);
    tx2 = router_tx_begin(r, p[1].number, 1, now);
    T_ASSERT(tx2 != 0 && tx2 != tx);
    T_EQ_INT(router_next(r, now), 0);
    (void)finish(r, now, 100);
    (void)router_tx_listeners(r, tx2, &heard);
    T_EQ_INT(heard, N - 1);
    T_EQ_INT(router_next(r, now), 1000);
    /* Listeners go in the middle of one: it still comes to its end. */
    now += 1000;
    T_EQ_INT(router_tick(r, now, 100), 100);
    for (i = 2; i < N; i++)
        router_drop(r, p[i].number);
    T_EQ_INT(router_next(r, now), 0);
    (void)finish(r, now, 100);
    (void)router_tx_listeners(r, tx2, &heard);
    T_EQ_INT(heard, 1);
    T_EQ_INT(router_next(r, now), 1000);
    router_free(r);
}

/* Lists on channels of their own. The last listener of each hops nearer or
 * farther, always in range, whenever its quality shows that a refresh has
 * seen the last hop: who counts the hops counts that list's refreshes. */
#define LISTS 8
#define PER_LIST 300

typedef struct {
    person p[LISTS * PER_LIST];
    uint32_t tx[LISTS], now, last[LISTS], worst[LISTS];
    unsigned n[LISTS];
    uint8_t q[LISTS];
} beat;

static void beat_look(beat *b, radio_router *r)
{
    size_t k, i, n;
    for (k = 0; k < LISTS; k++) {
        person *who = &b->p[k * PER_LIST + PER_LIST - 1];
        const router_listener *l = router_tx_listeners(r, b->tx[k], &n);
        for (i = 0; i < n && l[i].user != who; i++)
            ;
        if (i == n || l[i].quality == b->q[k])
            continue;
        if (b->n[k]++ && b->now - b->last[k] > b->worst[k])
            b->worst[k] = b->now - b->last[k];
        b->last[k] = b->now;
        b->q[k] = l[i].quality;
        who->pos = at(b->n[k] % 2 ? 55.9 : 53.6, -6.2, 35000, 0);
    }
}

/* A minute, ticked whenever router_next says so. A slice takes ms. */
static void beat_run(beat *b, size_t slice, uint32_t ms)
{
    const uint32_t t0 = 0xffff8000u; /* the clock wraps on the way */
    radio_router *r = router_new(NULL, crowd_pos, NULL);
    router_stats st;
    size_t i, sum = 0;
    memset(b, 0, sizeof *b);
    rng = 3;
    b->now = t0;
    for (i = 0; i < LISTS * PER_LIST; i++) {
        router_radio a = tuned(118000 + 100 * (uint32_t)(i / PER_LIST), 0, 3, 0);
        b->p[i].pos = i % PER_LIST == 0              ? at(53.4, -6.2, 1000, 0)
                      : i % PER_LIST == PER_LIST - 1 ? at(53.6, -6.2, 35000, 0)
                                                     : at(53 + uniform(), -7 + uniform(), 9000, 0);
        b->p[i].number = router_station(r, &b->p[i]);
        T_EQ_INT(router_set_radios(r, b->p[i].number, &a, 1), 0);
    }
    for (i = 0; i < LISTS; i++) {
        b->tx[i] = router_tx_begin(r, b->p[i * PER_LIST].number, 1, b->now);
        T_ASSERT(b->tx[i] != 0);
    }
    beat_look(b, r);
    while (b->now - t0 < 60500) {
        uint32_t wait = router_next(r, b->now);
        if (wait == 0) {
            (void)router_tick(r, b->now, slice);
            beat_look(b, r);
            wait = ms;
        }
        b->now += wait < 20 ? wait : 20; /* the owner's loop comes round */
    }
    router_get_stats(r, &st);
    for (i = 0; i < LISTS; i++)
        sum += b->n[i];
    T_EQ_INT(sum, st.refreshes); /* or the count says nothing */
    T_EQ_INT(st.overdue, 0);
    router_free(r);
}

static void test_next(void)
{
    static const uint32_t start[] = {5000, 0, 0x7ffffe00u, 0xfffffe00u, 0xfffff800u, 0xffffffffu};
    static beat large, small;
    size_t i;
    for (i = 0; i < sizeof start / sizeof start[0]; i++)
        next_times(start[i]);
    next_left();
    beat_run(&large, PLENTY, 0);
    beat_run(&small, 50, 0); /* slices that take no time: the very same */
    for (i = 0; i < LISTS; i++) {
        T_EQ_INT(large.n[i], 61); /* the first list and one refresh a second */
        T_EQ_INT(large.worst[i], 1000);
        T_EQ_INT(small.n[i], large.n[i]);
        T_EQ_INT(small.worst[i], large.worst[i]);
    }
    /* Slices of 2 ms: a list waits for its own (six or seven) and, at worst,
     * for all that were due at the same time. */
    beat_run(&small, 50, 2);
    for (i = 0; i < LISTS; i++) {
        T_ASSERT(small.n[i] >= large.n[i] - 1);
        T_ASSERT(small.worst[i] <= 1000 + 2 * 7 * LISTS);
    }
}

/* Stations leave while a pass is interrupted, and others get their places:
 * the pass finds the others, as they are, or nobody. */
static void test_reused(void)
{
    enum { N = 900, GONE = 600, MORE = 400 };
    static person p[N + MORE];
    static uint8_t seen[N + MORE];
    radio_router *r = router_new(NULL, crowd_pos, NULL);
    router_radio a = tuned(122800, 0, 3, 0);
    const router_listener *l;
    router_stats s0, s1;
    uint32_t tx, reused = 0;
    size_t i, n;
    rng = 11;
    memset(seen, 0, sizeof seen);
    for (i = 0; i < N; i++) {
        p[i].pos = at(50 + 2 * uniform(), 5 + 2 * uniform(), 9000, 0);
        p[i].number = router_station(r, &p[i]);
        T_EQ_INT(router_set_radios(r, p[i].number, &a, 1), 0);
    }
    tx = router_tx_begin(r, p[0].number, 1, 1000);
    (void)router_tick(r, 1000, PLENTY);
    (void)router_tx_listeners(r, tx, &n);
    T_EQ_INT(n, N - 1);
    router_get_stats(r, &s0);
    T_EQ_INT(router_tick(r, 2100, 10), 10);
    for (i = 1; i <= GONE; i++)
        router_drop(r, p[i].number);
    for (i = N; i < N + MORE; i++) { /* in reach, beyond it, on another channel, without a radio */
        p[i].pos = at((i % 4 == 1 ? -30 : 50) + 2 * uniform(), 5 + 2 * uniform(), 9000, 0);
        p[i].number = router_station(r, &p[i]);
        reused += (p[i].number & 0xfffffu) < N;
        a.freq_khz = i % 4 == 2 ? 118000 : 122800;
        if (i % 4 != 3)
            T_EQ_INT(router_set_radios(r, p[i].number, &a, 1), 0);
    }
    T_ASSERT(reused > 300);
    router_get_stats(r, &s1);
    T_EQ_INT(s1.refreshes, s0.refreshes);
    (void)router_tick(r, 2100, PLENTY);
    router_get_stats(r, &s1);
    T_EQ_INT(s1.refreshes, s0.refreshes + 1);
    l = router_tx_listeners(r, tx, &n);
    T_EQ_INT(n, N - 1 - GONE + MORE / 4);
    for (i = 0; i < n; i++) {
        const person *who = l[i].user;
        size_t k = (size_t)(who - p);
        T_ASSERT(who->number == l[i].station && !seen[k]++);
        T_ASSERT(k < N ? k > GONE : k % 4 == 0);
    }
    router_free(r);
}

/* HF: nothing bounds the reach, and a path takes long. */
static void test_hf(void)
{
    static person p[400];
    radio_router *r = router_new(NULL, crowd_pos, NULL);
    router_radio a = tuned(8870, 0, 3, 0);
    router_stats s0, s1;
    uint32_t tx;
    size_t i;
    rng = 5;
    for (i = 0; i < 400; i++) {
        p[i].pos = at(-80 + 160 * uniform(), 360 * uniform(), 30000, 0);
        p[i].number = router_station(r, &p[i]);
        T_EQ_INT(router_set_radios(r, p[i].number, &a, 1), 0);
    }
    router_get_stats(r, &s0);
    tx = router_tx_begin(r, p[0].number, 1, 1000);
    router_get_stats(r, &s1);
    T_EQ_INT(s1.paths - s0.paths, ROUTER_BEGIN_PATHS / ROUTER_HF_PATHS);
    T_EQ_INT(router_tick(r, 1000, 80), 10);
    (void)router_tick(r, 1000, PLENTY);
    router_get_stats(r, &s1);
    T_EQ_INT(s1.paths - s0.paths, 399); /* every one on the channel, once */
    T_EQ_INT(s1.incomplete, 0);
    T_ASSERT(s1.listeners > 0 && s1.listeners < 399);
    router_tx_end(r, tx);
    router_free(r);
}

/* Nobody that radio_path would accept is turned away before it is asked: at
 * the last place where a signal can still be heard, for any heights, kinds
 * and frequencies, one path is computed. Not many kilometres further none is. */
static void test_bound(void)
{
    static const uint32_t KHZ[] = {30000,  47000,  118000, 121500, 122800,  132000, 136975,
                                   243000, 299999, 300000, 390000, 1200000, 4000000};
    person a, b;
    unsigned i, missed = 0, wasted = 0, scalar;
    rng = 99;
    for (scalar = 0; scalar < 2; scalar++) {
        radio_router *r = router_new(NULL, crowd_pos, NULL);
        router_radio rx = tuned(0, 0, ROUTER_RX, 0), tx = tuned(0, 0, ROUTER_TX, 0);
        router_set_scalar(r, (int)scalar);
        a.number = router_station(r, &a);
        b.number = router_station(r, &b);
        for (i = 0; i < 1500; i++) {
            uint32_t khz = KHZ[pick(sizeof KHZ / sizeof KHZ[0])], num, reach;
            double h = pow(10.0, 1.0 + 4.0 * uniform()), k = pow(10.0, 1.0 + 4.0 * uniform());
            double bearing = uniform() * 6.2831853, d, lat0 = -70.0 + 140.0 * uniform(), lon0 = 360.0 * uniform();
            router_stats s0, s1;
            unsigned far;
            if (khz == 118000)
                khz += 25 * pick(700);
            if (pick(10) == 0)
                h = -100.0;
            a.pos = at(lat0, lon0, h, (int)pick(2));
            b.pos = at(lat0, lon0, k, (int)pick(2));
            reach = radio_reach_cm(&a.pos, b.pos.alt_cm, b.pos.ground, khz * 1000u);
            for (far = 0; far < 2; far++) {
                /* great circle from a */
                double rad = 3.14159265358979 / 180.0, p1 = lat0 * rad, p2, l2;
                d = (reach * (far ? 1.02 : 0.99999) + (far ? 7000000.0 : 0.0)) / 637100000.0;
                p2 = asin(sin(p1) * cos(d) + cos(p1) * sin(d) * cos(bearing));
                l2 = atan2(sin(bearing) * sin(d) * cos(p1), cos(d) - sin(p1) * sin(p2));
                b.pos.lat = (uint32_t)((p2 / rad + 90.0) * DEG);
                b.pos.lon = a.pos.lon + (uint32_t)(int64_t)(l2 / rad * DEG);
                rx.freq_khz = tx.freq_khz = khz;
                T_EQ_INT(router_set_radios(r, a.number, &tx, 1), 0);
                T_EQ_INT(router_set_radios(r, b.number, &rx, 1), 0);
                router_moved(r, a.number);
                router_moved(r, b.number);
                (void)router_tick(r, i * 1000u, 0);
                router_get_stats(r, &s0);
                num = router_tx_begin(r, a.number, 1, i * 1000u);
                router_get_stats(r, &s1);
                T_ASSERT(num != 0);
                router_tx_end(r, num);
                if (far)
                    wasted += s1.paths != s0.paths;
                else
                    missed += s1.paths == s0.paths;
            }
        }
        router_free(r);
    }
    T_EQ_INT(missed, 0);
    T_ASSERT(wasted < 300); /* one in ten: low masts and high aircraft share a bound */
}

/* ---- many sites, and clients that do their worst ------------------------------------- */

/* A controller: sites within so many degrees of a place, and radios that have
 * all of them, or each some. */
static void controller(world *w, unsigned me, double lat, double lon, double spread, unsigned nsite,
                       const uint32_t *khz, unsigned nradio, int all, unsigned groups)
{
    model_station *s = &w->st[me];
    router_radio a[ROUTER_RADIOS];
    unsigned i, k;
    memset(s, 0, sizeof *s);
    s->used = 1;
    s->number = router_station(w->r, s);
    for (i = 0; i < nsite; i++)
        s->site[i] = at(lat + spread * (2.0 * uniform() - 1.0), lon + 1.6 * spread * (2.0 * uniform() - 1.0),
                        50.0 + 1500.0 * uniform(), 1);
    T_EQ_INT(router_set_sites(w->r, s->number, s->site, nsite), 0);
    s->nsite = nsite;
    for (i = 0; i < nradio; i++) {
        a[i] = tuned(khz[i], (uint8_t)i, 3, (uint8_t)(groups ? pick(groups) : 0u));
        for (k = 0; k < nsite; k++)
            if (all || pick(3) == 0 || (a[i].nsites == 0 && k == nsite - 1u))
                a[i].site[a[i].nsites++] = (uint8_t)k;
    }
    T_EQ_INT(router_set_radios(w->r, s->number, a, nradio), 0);
    memcpy(s->radio, a, nradio * sizeof *a);
    s->nradio = nradio;
}

/* Until every list is whole and nothing is left to do, in slices; or -1. */
static int settle(world *w, size_t budget)
{
    unsigned i;
    for (i = 0; i < 2000000u; i++) {
        router_stats st;
        size_t slice = budget < PLENTY ? 1u + pick((unsigned)budget) : budget;
        T_ASSERT(router_tick(w->r, w->now, slice) <= slice);
        router_get_stats(w->r, &st);
        if (st.incomplete == 0 && router_next(w->r, w->now) != 0)
            return 0;
    }
    return -1;
}

/* Controllers with up to 64 sites and 1 to 6 radios, aircraft among them:
 * always the best of all pairs, also when a budget ends amid them. */
static void test_many_sites(const terrain *t)
{
    static world w;
    static const uint32_t KHZ[] = {118100, 118100, 122800, 125500, 243000, 5520};
    unsigned seed, i, k;
    g_lat = 50.0;
    g_lon = 5.0;
    for (seed = 1; seed <= 36 && !w.bad; seed++) {
        rng = 0xa0761d6478bd642fu * seed;
        world_open(&w, seed % 3u ? t : NULL, 7);
        for (i = 0; i < w.n; i++) {
            uint32_t khz[6];
            unsigned most = seed % 6u == 0 ? 64u : 20u;
            double lat = 50.0 + 3.0 * (2.0 * uniform() - 1.0), lon = 5.0 + 5.0 * (2.0 * uniform() - 1.0);
            for (k = 0; k < 6; k++)
                khz[k] = KHZ[pick(seed % 5u ? 5u : 6u)];
            if (i > 1 && pick(3) == 0)
                plane(&w, i, somewhere(0), khz[0], khz[1], (uint8_t)pick(2));
            else
                controller(&w, i, lat, lon, pick(3) ? 1.5 : 0.1, most - pick(most / 2u), khz, 1u + pick(6),
                           (int)pick(2), pick(3) ? 0u : 3u);
        }
        for (i = 0; i < 3; i++)
            key(&w, i);
        T_EQ_INT(settle(&w, seed % 2u ? PLENTY : 40u), 0);
        compare_all(&w, "many sites");
        w.now += 1100;
        T_EQ_INT(settle(&w, seed % 2u ? 40u : PLENTY), 0);
        compare_all(&w, "refreshed");
        router_free(w.r);
        if (w.bad)
            fprintf(stderr, "  seed %u\n", seed);
    }
}

/* 32 radios on one frequency are one search, or one for each set of sites. */
static void test_equal_frequencies(void)
{
    static world w;
    uint32_t khz[ROUTER_RADIOS];
    router_stats s0, s1;
    unsigned i, all;
    for (i = 0; i < ROUTER_RADIOS; i++)
        khz[i] = 122800;
    for (all = 0; all < 2; all++) {
        const router_listener *l;
        rng = 77;
        world_open(&w, NULL, 3);
        controller(&w, 0, 50.0, 5.0, 1.0, all ? 64 : 12, khz, ROUTER_RADIOS, (int)all, 0);
        controller(&w, 1, 50.5, 5.0, 1.0, all ? 64 : 12, khz, ROUTER_RADIOS, (int)all, 0);
        plane(&w, 2, at(50.2, 5.0, 9000, 0), 122800, 0, 0);
        router_get_stats(w.r, &s0);
        T_ASSERT(talk(&w, 0, UINT32_MAX) != 0);
        T_EQ_INT(settle(&w, PLENTY), 0);
        router_get_stats(w.r, &s1);
        T_ASSERT((l = heard_by(&w, w.st[0].tx, 1)) != NULL && l->n == ROUTER_HEARD);
        T_ASSERT(heard_by(&w, w.st[0].tx, 2) != NULL);
        T_ASSERT(s1.paths - s0.paths <= (all ? 8u : 32u * 8u));
        w.st[0].tx_mask = UINT32_MAX;
        for (i = 0; i < w.n && !all; i++)
            w.st[0].told[i] = heard_by(&w, w.st[0].tx, i) != NULL;
        if (!all) {
            model_refresh(&w, 0);
            compare(&w, 0, "one frequency");
        }
        router_free(w.r);
    }
}

/* Two controllers of 64 sites each on 32 channels who do not hear each other
 * though every pair might: what they take beyond the usual is for everybody,
 * and there is more of it with time. */
static void test_allowance(void)
{
    static world w;
    uint32_t khz[ROUTER_RADIOS], tx;
    router_stats s0, s1;
    unsigned i, k;
    double gap;
    size_t first = 0, last = 0;
    for (i = 0; i < ROUTER_RADIOS; i++)
        khz[i] = 130000 + 25 * i;
    rng = 5;
    world_open(&w, NULL, 2);
    for (gap = 0.5; gap < 5.0; gap += 0.01) { /* just too far */
        radio_pos p = at(48.0, 5.0, 500, 1), q = at(48.0 + gap, 5.0, 500, 1);
        radio_link link;
        radio_path(NULL, NULL, &p, &q, khz[0] * 1000u, &link);
        if (link.snr_db < RADIO_SNR_EDGE - 1.0f)
            break;
    }
    for (i = 0; i < 2; i++) {
        controller(&w, i, 48.0, 5.0, 0.0, 64, khz, ROUTER_RADIOS, 1, 0);
        for (k = 0; k < 64; k++) /* two clusters, back to back */
            w.st[i].site[k] = at(48.0 + (i ? gap + 0.0005 * k : -0.0005 * k), 5.0, 500, 1);
        T_EQ_INT(router_set_sites(w.r, w.st[i].number, w.st[i].site, 64), 0);
    }
    router_on_change(w.r, NULL, NULL);
    for (i = 0; i < 12; i++) {
        (void)router_tick(w.r, w.now, 0);
        router_get_stats(w.r, &s0);
        tx = router_tx_begin(w.r, w.st[0].number, UINT32_MAX, w.now);
        T_ASSERT(tx != 0);
        T_EQ_INT(settle(&w, PLENTY), 0);
        T_EQ_INT(listeners(&w, tx), 0);
        router_tx_end(w.r, tx);
        router_get_stats(w.r, &s1);
        last = (size_t)(s1.paths - s0.paths);
        first = i ? first : last;
        T_ASSERT(s1.work - s0.work >= 32u * 64u * 64u); /* pairs that were looked at */
    }
    T_ASSERT(first > 32u * 1000u); /* all that could be */
    T_ASSERT(last <= 1000);        /* 64 pairs on the first channels, a few on the rest */
    w.now += 400;
    (void)router_tick(w.r, w.now, 0);
    router_get_stats(w.r, &s0);
    tx = router_tx_begin(w.r, w.st[0].number, UINT32_MAX, w.now);
    T_EQ_INT(settle(&w, PLENTY), 0);
    router_get_stats(w.r, &s1);
    T_ASSERT(s1.paths - s0.paths > 30000 && s1.paths - s0.paths < 42000);
    router_free(w.r);
}

/* A hundred stations pass a transmission on to a channel each: the 64 that
 * hear it best do, and what goes out and in stays the best there is. */
static void test_many_relays(void)
{
    enum { N = 100 };
    static person p[2 * N + 1];
    radio_router *r = router_new(NULL, crowd_pos, NULL);
    router_radio a[2];
    const router_listener *l;
    uint8_t q[N], on[N];
    size_t n, i, passed = 0;
    unsigned all;
    uint32_t tx;
    p[2 * N].pos = at(50, 5, 3000, 0);
    p[2 * N].number = router_station(r, &p[2 * N]);
    a[0] = tuned(118000, 0, 3, 1);
    T_EQ_INT(router_set_radios(r, p[2 * N].number, a, 1), 0);
    for (all = N; all >= 60; all -= 40) { /* and with 60 of them, everybody's is */
        unsigned worst = 255, best = 0;
        memset(q, 0, sizeof q);
        memset(on, 0, sizeof on);
        passed = 0;
        for (i = 0; i < all; i++) {
            size_t far = i * 37u % N;
            p[i].pos = at(50 + 0.5 + 0.02 * (double)far, 5, 3000, 0);
            p[i].number = router_station(r, &p[i]);
            a[0] = tuned(118000, 0, 3, 1);
            a[1] = tuned(130000 + 25 * (uint32_t)i, 1, 3, 1);
            T_EQ_INT(router_set_radios(r, p[i].number, a, 2), 0);
            p[N + i].pos = p[i].pos; /* who has only that channel */
            p[N + i].number = router_station(r, &p[N + i]);
            T_EQ_INT(router_set_radios(r, p[N + i].number, &a[1], 1), 0);
        }
        (void)router_tick(r, 1000, 0);
        tx = router_tx_begin(r, p[2 * N].number, 1, 1000);
        (void)router_tick(r, 1000, PLENTY);
        l = router_tx_listeners(r, tx, &n);
        for (i = 0; i < n; i++) {
            size_t k = (size_t)((const person *)l[i].user - p);
            if (k < N) {
                q[k] = l[i].quality;
            } else {
                on[k - N] = 1;
                passed++;
            }
        }
        T_EQ_INT(passed, all < 64u ? all : 64u);
        for (i = 0; i < all; i++) {
            T_ASSERT(q[i] != 0);
            if (on[i])
                worst = q[i] < worst ? q[i] : worst;
            else
                best = q[i] > best ? q[i] : best;
        }
        T_ASSERT(worst >= best);
        router_tx_end(r, tx);
        for (i = 0; i < all; i++) {
            router_drop(r, p[i].number);
            router_drop(r, p[N + i].number);
        }
    }
    router_free(r);
}

/* A coupling station that retunes all the time has the transmission looked at
 * more often for a while, then no more than the others; and never keeps a
 * pass from its end. */
static void test_restless(void)
{
    static person p[CROWD];
    size_t i, n;
    unsigned small;
    for (small = 0; small < 2; small++) {
        radio_router *r = router_new(NULL, crowd_pos, NULL);
        router_radio a[2];
        router_stats s0, s1;
        uint32_t tx, now = 1000, ms;
        rng = 9;
        a[0] = tuned(118000, 0, 3, 0);
        for (i = 0; i < 600; i++) {
            p[i].pos = at(50 + uniform(), 5 + uniform(), 9000, 0);
            p[i].number = router_station(r, &p[i]);
            T_EQ_INT(router_set_radios(r, p[i].number, a, 1), 0);
        }
        a[0].group = a[1].group = 1;
        tx = router_tx_begin(r, p[0].number, 1, now);
        (void)router_tick(r, now, PLENTY);
        router_get_stats(r, &s0);
        for (ms = 0; ms < 20000; ms += 10) {
            now += 10;
            if (ms % 50u == 0) {
                a[1] = tuned(130000 + 25 * (ms / 50u % 8u), 1, 3, 1);
                a[0] = tuned(118000, 0, 3, 1);
                T_EQ_INT(router_set_radios(r, p[1].number, a, 2), 0);
            }
            (void)router_tick(r, now, small ? 20 : PLENTY); /* a pass is 30 of those */
        }
        router_get_stats(r, &s1);
        T_ASSERT(s1.refreshes - s0.refreshes >= 14);
        T_ASSERT(s1.refreshes - s0.refreshes <= 8 + 2 * 21);
        /* The last change is in the list within a second. */
        a[0] = tuned(a[1].freq_khz, 0, 1, 0);
        T_EQ_INT(router_set_radios(r, p[2].number, a, 1), 0);
        for (ms = 0; ms <= 1400; ms += 10)
            (void)router_tick(r, now += 10, small ? 20 : PLENTY);
        {
            const router_listener *l = router_tx_listeners(r, tx, &n);
            T_EQ_INT(n, 599);
            for (i = 0; i < n && l[i].user != &p[2]; i++) {
            }
            T_ASSERT(i < n && l[i].coupled);
        }
        router_free(r);
    }
}

/* All leave at once, by moving: taken off in slices, while more goes on. */
static void test_departure(void)
{
    static person p[CROWD];
    radio_router *r = router_new(NULL, crowd_pos, NULL);
    router_radio a = tuned(122800, 0, 3, 0);
    router_stats s0, s1;
    uint32_t tx;
    size_t i, n, last;
    unsigned tick = 0;
    rng = 21;
    for (i = 0; i < CROWD; i++) {
        p[i].pos = at(50 + uniform(), 5 + uniform(), 9000, 0);
        p[i].number = router_station(r, &p[i]);
        T_EQ_INT(router_set_radios(r, p[i].number, &a, 1), 0);
    }
    tx = router_tx_begin(r, p[0].number, 1, 1000);
    (void)router_tick(r, 1000, PLENTY);
    (void)router_tx_listeners(r, tx, &n);
    T_EQ_INT(n, CROWD - 1);
    for (i = 1; i < CROWD; i++)
        if (i % 10u)
            p[i].pos = at(-50, 5, 9000, 0);
    for (i = 0; i < 40; i++)
        (void)router_tick(r, 1000 + 60 * (uint32_t)i, 0); /* asked for all positions */
    for (last = n; tick < 2000; tick++) {
        router_get_stats(r, &s0);
        (void)router_tick(r, 4000, 10);
        router_get_stats(r, &s1);
        T_ASSERT(s1.work - s0.work < 200000);
        (void)router_tx_listeners(r, tx, &n);
        T_ASSERT(n <= last);
        if (n < last && n > CROWD / 10u + 50u) { /* some leave altogether meanwhile, first and last of the list */
            size_t k;
            for (i = 0; i < 40; i++) {
                k = 1u + pick(CROWD - 1u);
                router_drop(r, p[k].number);
                p[k].number = ROUTER_NONE;
            }
            (void)router_tx_listeners(r, tx, &n);
        }
        last = n;
        if (s1.refreshes != s0.refreshes)
            break;
    }
    T_ASSERT(tick > 5 && tick < 2000);
    for (i = 1, last = 0; i < CROWD; i++)
        last += i % 10u == 0 && p[i].number != ROUTER_NONE;
    (void)router_tx_listeners(r, tx, &n);
    T_EQ_INT(n, last);
    router_free(r);
}

/* A station that changes while its search waits for the next tick is looked at
 * anew, and so is everybody when the talker does. */
static void test_changed_amid(void)
{
    static world w;
    unsigned round, i, amid = 0;
    rng = 41;
    for (round = 0; round < 60; round++) {
        const uint32_t khz = 118000;
        const router_listener *l;
        router_stats s0, s1;
        uint32_t tx, ms;
        float snr;
        world_open(&w, NULL, 2);
        router_on_change(w.r, NULL, NULL);
        controller(&w, 0, 48.0, 5.0, 0.05, 64, &khz, 1, 1, 0);
        controller(&w, 1, 49.5, 5.0, 0.3, 64, &khz, 1, 1, 0); /* behind the horizon: a long search */
        (void)router_tick(w.r, w.now, PLENTY);
        tx = talk(&w, 0, 1);
        T_EQ_INT(settle(&w, PLENTY), 0);
        T_ASSERT(tx != 0 && heard_by(&w, tx, 1) != NULL);
        w.now += 1100;
        for (ms = 1u + pick(12); ms > 0; ms--) /* a path or so each */
            (void)router_tick(w.r, w.now, 1);
        router_get_stats(w.r, &s0);
        i = round % 2u;
        if (round % 4u < 2u) { /* other places: far away, or the nearest of them gone */
            unsigned k;
            for (k = 0; k < 64; k++)
                if (i ? w.st[i].site[k].lat < at(49.6, 0, 0, 0).lat : w.st[i].site[k].lat > at(47.98, 0, 0, 0).lat)
                    w.st[i].site[k] = at(i ? 49.7 : 47.96, 5.0, 300, 1);
            T_EQ_INT(router_set_sites(w.r, w.st[i].number, w.st[i].site, 64), 0);
        } else if (i) { /* only one of them */
            w.st[i].radio[0].nsites = 1;
            T_EQ_INT(router_set_radios(w.r, w.st[i].number, w.st[i].radio, 1), 0);
        } else {
            w.st[0].site[0] = at(48.1, 5.0, 1000, 1);
            T_EQ_INT(router_set_sites(w.r, w.st[0].number, w.st[0].site, 64), 0);
        }
        T_EQ_INT(settle(&w, 3), 0);
        router_get_stats(w.r, &s1);
        amid += s1.refreshes > s0.refreshes;
        snr = best_snr(&w, &w.st[0], &w.st[0].radio[0], &w.st[1], &w.st[1].radio[0]);
        l = heard_by(&w, tx, 1);
        T_EQ_INT(l ? l->quality : 0, radio_quality(snr, l != NULL)); /* at the edge as it was before */
        router_free(w.r);
    }
    T_ASSERT(amid > 40);
}

/* Coupling stations that change amid a pass: what it knows of them is old,
 * and as soon as it ends another one puts it right. */
static void test_coupler_amid(void)
{
    enum { N = 200, FROM = 5, TO = 6 };
    static person p[N];
    unsigned when, how;
    size_t i, n;
    for (when = 0; when < 40; when++)
        for (how = 0; how < 4; how++) {
            radio_router *r = router_new(NULL, crowd_pos, NULL);
            router_radio a[2];
            const router_listener *l;
            router_stats st;
            int from = 0, to = 0;
            uint32_t tx;
            for (i = 0; i < N; i++) {
                p[i].pos = at(50 + (i > 1 && i < 5 ? 0.5 : 0.001 * (double)i), 5, 3000, 0); /* 1 is looked at first */
                p[i].number = router_station(r, &p[i]);
                /* 1 to 4 couple; two listen to what may go out; the others to the talker */
                a[0] = tuned(i == FROM ? 130000 : i == TO ? 131000 : 118000, 0, 3, i == 1 && how != 3);
                a[1] = tuned(130000, 1, 3, how != 3);
                if (i > 1 && i < 5)
                    a[0].group = a[1].group = 1, a[1].freq_khz = 132000;
                T_EQ_INT(router_set_radios(r, p[i].number, a, i && i < 5 ? 2 : 1), 0);
            }
            (void)router_tick(r, 1000, PLENTY);
            tx = router_tx_begin(r, p[0].number, 1, 1000);
            (void)router_tick(r, 1000, PLENTY);
            if (how == 3) { /* couples only now, and nothing goes out yet */
                a[0] = tuned(118000, 0, 3, 1);
                a[1] = tuned(130000, 1, 3, 1);
                T_EQ_INT(router_set_radios(r, p[1].number, a, 2), 0);
            }
            for (i = 0; i < when; i++)
                (void)router_tick(r, 2100, when < 20 ? 1 : 10);
            a[0] = tuned(118000, 0, 3, how % 2u == 0);
            a[1] = tuned(131000, 1, 3, how % 2u == 0);
            if (how != 2) { /* another channel, coupled or no longer */
                T_EQ_INT(router_set_radios(r, p[1].number, a, 2), 0);
            } else { /* somebody else in its place */
                router_drop(r, p[1].number);
                p[1].number = router_station(r, &p[1]);
                a[0].freq_khz = 125000;
                T_EQ_INT(router_set_radios(r, p[1].number, a, 2), 0);
            }
            for (i = 0; i < 1000; i++) {
                (void)router_tick(r, 2100, 50);
                router_get_stats(r, &st);
                if (router_next(r, 2100) != 0)
                    break;
            }
            T_ASSERT(i < 1000);
            l = router_tx_listeners(r, tx, &n);
            for (i = 0; i < n; i++) {
                from |= l[i].user == &p[FROM];
                to |= l[i].user == &p[TO];
            }
            T_EQ_INT(from, 0);
            T_EQ_INT(to, how == 0);
            router_free(r);
        }
}

/* One transmission that takes very long, and many that do not: these have
 * their turn in between. */
static void test_turns(void)
{
    static person p[42];
    static radio_pos site[2][ROUTER_SITES];
    static router_radio a[ROUTER_RADIOS];
    radio_router *r = router_new(NULL, crowd_pos, NULL);
    router_radio one = tuned(118000, 0, 3, 0);
    router_stats s0, s1;
    double gap;
    size_t i, k;
    for (gap = 0.5; gap < 5.0; gap += 0.01) {
        radio_pos x = at(48.0, 5.0, 500, 1), y = at(48.0 + gap, 5.0, 500, 1);
        radio_link link;
        radio_path(NULL, NULL, &x, &y, 130000000, &link);
        if (link.snr_db < RADIO_SNR_EDGE - 1.0f)
            break;
    }
    for (i = 0; i < 42; i++) {
        p[i].pos = at(48.0, 5.0, 3000, 0);
        p[i].number = router_station(r, &p[i]);
        if (i > 1) {
            one.freq_khz = 118000 + 25 * (uint32_t)(i / 2u);
            T_EQ_INT(router_set_radios(r, p[i].number, &one, 1), 0);
            continue;
        }
        for (k = 0; k < ROUTER_SITES; k++)
            site[i][k] = at(48.0 + (i ? gap + 0.0005 * (double)k : -0.0005 * (double)k), 5.0, 500, 1);
        for (k = 0; k < ROUTER_RADIOS * ROUTER_SITES; k++) {
            router_radio *x = &a[k / ROUTER_SITES];
            if (k % ROUTER_SITES == 0)
                *x = tuned(130000 + 25 * (uint32_t)(k / ROUTER_SITES), (uint8_t)(k / ROUTER_SITES), 3, 0);
            x->site[x->nsites++] = (uint8_t)(k % ROUTER_SITES);
        }
        T_EQ_INT(router_set_sites(r, p[i].number, site[i], ROUTER_SITES), 0);
        T_EQ_INT(router_set_radios(r, p[i].number, a, ROUTER_RADIOS), 0);
    }
    (void)router_tick(r, 1000, 0);
    T_ASSERT(router_tx_begin(r, p[0].number, UINT32_MAX, 1000) != 0);
    (void)router_tick(r, 1000, PLENTY); /* first in the queue */
    for (i = 2; i < 42; i += 2) {
        (void)router_tick(r, 1001, 0);
        T_ASSERT(router_tx_begin(r, p[i].number, 1, 1001) != 0);
    }
    (void)router_tick(r, 1600, 0); /* the allowance is back */
    router_get_stats(r, &s0);
    for (k = 0; k < 9; k++)
        T_ASSERT(router_tick(r, 2100, 1000) <= 1000);
    router_get_stats(r, &s1);
    T_EQ_INT(s1.refreshes - s0.refreshes, 20);
    for (; k < 1000 && router_next(r, 2100) == 0; k++)
        (void)router_tick(r, 2100, 1000);
    T_ASSERT(k > 100 && k < 300);
    router_get_stats(r, &s1);
    T_EQ_INT(s1.refreshes - s0.refreshes, 21);
    router_free(r);
}

/* Between two ticks all calls together have so much and no more; and what
 * they go over is counted. */
static void test_between_ticks(void)
{
    static person p[CROWD];
    radio_router *r = router_new(NULL, crowd_pos, NULL);
    router_radio a = tuned(122800, 0, 3, 0);
    router_stats s0, s1;
    size_t i, k, n;
    uint32_t tx[60], alone;
    rng = 51;
    for (i = 0; i < CROWD; i++) {
        p[i].pos = at(50 + uniform(), 5 + uniform(), 9000, 0);
        p[i].number = router_station(r, &p[i]);
        T_EQ_INT(router_set_radios(r, p[i].number, &a, 1), 0);
    }
    for (k = 0; k < 2; k++) {
        (void)router_tick(r, 1000, 0);
        router_get_stats(r, &s0);
        for (i = 0; i < 30; i++)
            T_ASSERT((tx[30 * k + i] = router_tx_begin(r, p[30 * k + i].number, 1, 1000)) != 0);
        router_get_stats(r, &s1);
        T_ASSERT(s1.paths - s0.paths >= ROUTER_SPARE_PATHS / 2u && s1.paths - s0.paths <= ROUTER_SPARE_PATHS);
        T_ASSERT(s1.work - s0.work >= 4u * CROWD); /* four of them have looked */
        T_ASSERT(s1.work - s0.work <= 1000000u);
        (void)router_tx_listeners(r, tx[30 * k], &n);
        T_ASSERT(n <= ROUTER_BEGIN_PATHS && n > ROUTER_BEGIN_PATHS - 60u); /* without those who talk already */
        (void)router_tx_listeners(r, tx[30 * k + 29], &n);
        T_EQ_INT(n, 0);
    }
    p[60].pos = at(-60, 5, 9000, 0); /* nobody hears it, but everybody is asked */
    router_moved(r, p[60].number);
    (void)router_tick(r, 1000, PLENTY);
    router_get_stats(r, &s0);
    alone = router_tx_begin(r, p[60].number, 1, 1000);
    router_get_stats(r, &s1);
    T_ASSERT(s1.paths == s0.paths && s1.work - s0.work >= CROWD);
    router_tx_end(r, alone);
    for (i = 0; i < 60; i++) {
        (void)router_tx_listeners(r, tx[i], &n);
        T_EQ_INT(n, CROWD - 61);
    }
    router_free(r);
}

/* What a call took, in receivers gone over; a path is as much as 256. */
typedef struct {
    router_stats before;
    uint64_t most[6];
} meter;

static void meter_on(meter *m, const radio_router *r) { router_get_stats(r, &m->before); }

static void meter_off(meter *m, const radio_router *r, int call)
{
    router_stats s;
    uint64_t v;
    router_get_stats(r, &s);
    v = s.work - m->before.work + 256u * (s.paths - m->before.paths);
    m->most[call] = v > m->most[call] ? v : m->most[call];
}

/* Clients that do the worst they can, beside others that just talk: 32
 * channels or 32 times one, 64 sites everywhere, coupling from everything to
 * everything, keying, retuning and moving all the time. No call takes more
 * than its share, and the others notice nothing. */
static void test_worst(void)
{
    enum { BAD = 48, SLICE = 300 };
    static person p[BAD + 4];
    static router_radio a[BAD][ROUTER_RADIOS];
    static radio_pos site[BAD][ROUTER_SITES];
    static uint32_t tx[BAD];
    radio_router *r = router_new(NULL, crowd_pos, NULL);
    router_radio good = tuned(118000, 0, 3, 0);
    meter m;
    uint32_t now = 1000, ms, good_tx, lists = 0, away = 0, since = 0, late = 0, slow = 0;
    size_t i, k, j, n;
    memset(&m, 0, sizeof m);
    memset(a, 0, sizeof a);
    rng = 31;
    for (i = 0; i < 4; i++) {
        p[BAD + i].pos = at(48.0 + 0.1 * (double)i, 5, 9000, 0);
        p[BAD + i].number = router_station(r, &p[BAD + i]);
        T_EQ_INT(router_set_radios(r, p[BAD + i].number, &good, 1), 0);
    }
    good_tx = router_tx_begin(r, p[BAD].number, 1, now);
    for (i = 0; i < BAD; i++) {
        double lat = 48.0 + (i / 3u % 2u ? 1.7 : 0.0);
        tx[i] = 0;
        p[i].pos = at(lat, 5, 3000, 1);
        p[i].number = router_station(r, &p[i]);
        for (k = 0; k < ROUTER_SITES; k++)
            site[i][k] = at(lat + 0.1 * uniform(), 5 + 0.1 * uniform(), 100, 1);
        for (k = 0; k < ROUTER_RADIOS; k++) {
            static const uint32_t BASE[3] = {130000, 122800, 130000};
            router_radio *x = &a[i][k];
            *x = tuned(BASE[i % 3u] + (i % 3u == 1 ? 0u : 25u * (uint32_t)k), (uint8_t)k, 3, i % 3u == 2 ? (uint8_t)(1u + k / 8u) : 0);
            for (j = 0; j < ROUTER_SITES && (i % 6u != 2 || k % 2u); j++) /* or where the station is */
                x->site[x->nsites++] = (uint8_t)j;
        }
        T_EQ_INT(router_set_sites(r, p[i].number, site[i], ROUTER_SITES), 0);
        T_EQ_INT(router_set_radios(r, p[i].number, a[i], ROUTER_RADIOS), 0);
        (void)router_tick(r, now, 0);
    }
    for (ms = 0; ms < 8000; ms++) {
        now++;
        i = ms % 100u;
        if (i < BAD) {
            unsigned what = ms / 100u % 4u;
            if (what % 2u == 0) {
                meter_on(&m, r);
                if (tx[i])
                    router_tx_end(r, tx[i]);
                meter_off(&m, r, 1);
                meter_on(&m, r);
                tx[i] = router_tx_begin(r, p[i].number, i % 2u ? 0xffffu : UINT32_MAX, now);
                meter_off(&m, r, 0);
            }
            meter_on(&m, r);
            if (what == 0) {
                site[i][ms % 64u].lon += 100u;
                T_EQ_INT(router_set_sites(r, p[i].number, site[i], ROUTER_SITES), 0);
                meter_off(&m, r, 3);
            } else if (what == 1) {
                p[i].pos.lon += 100u;
                router_moved(r, p[i].number);
                meter_off(&m, r, 4);
            } else {
                a[i][31].freq_khz ^= 64u;
                T_EQ_INT(router_set_radios(r, p[i].number, a[i], ROUTER_RADIOS), 0);
                meter_off(&m, r, 2);
            }
        }
        /* One of the others goes out of reach, or comes back; one keys. */
        if (ms % 1700u == 850u) {
            away = !away;
            since = now;
            p[BAD + 1].pos = at(away ? 20 : 48.1, 5, 9000, 0);
            router_moved(r, p[BAD + 1].number);
        }
        if (ms % 500u == 499u) {
            uint32_t x = router_tx_begin(r, p[BAD + 2].number, 1, now);
            for (k = 0; k < 50; k++) {
                (void)router_tx_listeners(r, x, &n);
                if (n >= (away ? 1u : 2u))
                    break;
                meter_on(&m, r);
                (void)router_tick(r, now, SLICE);
                meter_off(&m, r, 5);
            }
            slow = k > slow ? (uint32_t)k : slow;
            router_tx_end(r, x);
        }
        if (ms % 2u == 0) {
            const router_listener *l;
            int there = 0;
            meter_on(&m, r);
            T_ASSERT(router_tick(r, now, SLICE) <= SLICE);
            meter_off(&m, r, 5);
            l = router_tx_listeners(r, good_tx, &n);
            for (k = 0; k < n; k++)
                there |= l[k].user == &p[BAD + 1];
            if (since && there != !away)
                late = now - since > late ? now - since : late;
            else if (since) {
                since = 0;
                lists++;
            }
        }
    }
    T_ASSERT(lists >= 4);
    T_ASSERT(late <= 1100); /* the refresh, if not at once */
    T_ASSERT(slow <= 2);
    /* In paths of 256: begin 512, tuning 256, a slice 300; and what is not cut. */
    T_ASSERT(m.most[0] < 2 * 512 * 256 + 200000);
    for (i = 1; i < 5; i++) /* ends, retunes, sites, moves: they look at what is to be heard now */
        T_ASSERT(m.most[i] < 2 * 256 * 256 + 200000);
    T_ASSERT(m.most[5] < 2 * SLICE * 256 + 200000);
    if (getenv("ROUTER_WORST"))
        fprintf(stderr, "most: %llu %llu %llu %llu %llu %llu, late %u, slow %u, lists %u\n", (unsigned long long)m.most[0],
                (unsigned long long)m.most[1], (unsigned long long)m.most[2], (unsigned long long)m.most[3],
                (unsigned long long)m.most[4], (unsigned long long)m.most[5], late, slow, lists);
    router_free(r);
}

/* ---- without memory ------------------------------------------------------------------- */

typedef struct {
    long n, fail_at, fail_for;
    long live;
} allocator;

static void *failing(void *ctx, void *p, size_t n)
{
    allocator *a = ctx;
    void *q;
    if (n == 0) {
        a->live -= p != NULL;
        free(p);
        return NULL;
    }
    a->n++;
    if (a->n >= a->fail_at && a->n < a->fail_at + a->fail_for)
        return NULL;
    q = realloc(p, n);
    a->live += p == NULL && q != NULL;
    return q;
}

static void test_no_memory(void)
{
    static world w;
    static const long LENGTH[] = {1, 3, 1000000};
    long at_n, total = 0;
    unsigned l, i, step;
    for (l = 0; l < 3; l++) {
        for (at_n = 1; at_n < 4000; at_n += l == 2 ? 7 : 1) {
            allocator a = {0, 0, 0, 0};
            router_stats st;
            rng = 4242;
            g_lat = 50.0;
            g_lon = 5.0;
            world_open(&w, NULL, 20);
            a.fail_at = at_n;
            a.fail_for = LENGTH[l];
            router_set_realloc(w.r, failing, &a);
            for (step = 0; step < 160; step++) {
                event(&w);
                if (step % 4u == 0) {
                    w.now += 200;
                    (void)router_tick(w.r, w.now, 50);
                }
            }
            check_stats(&w);
            total = a.n;
            /* Memory is back: in two refreshes all is right. */
            a.fail_for = 0;
            for (i = 0; i < w.n; i++)
                if (!w.st[i].used)
                    create(&w, i, 0);
            ticks(&w, 45, PLENTY);
            compare_loosely(&w);
            for (i = 0; i < w.n; i++)
                if (w.st[i].used)
                    leave(&w, i);
            router_get_stats(w.r, &st);
            T_EQ_INT(st.stations + st.radios + st.channels + st.transmissions + st.listeners, 0);
            router_free(w.r);
            T_EQ_INT(a.live, 0);
            if (at_n > total)
                break;
        }
        T_ASSERT(total > 100); /* and each of them has failed */
    }
}

/* ---- */

static terrain *read_terrain(uint8_t **bytes)
{
    FILE *f = fopen("tests/fixtures/radio/terrain-10.bin", "rb");
    char err[128] = "";
    terrain *t = NULL;
    long n;
    *bytes = NULL;
    T_ASSERT(f != NULL);
    if (f == NULL)
        return NULL;
    if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) > 0 && fseek(f, 0, SEEK_SET) == 0 &&
        (*bytes = malloc((size_t)n)) != NULL && fread(*bytes, 1, (size_t)n, f) == (size_t)n)
        t = terrain_open(*bytes, (size_t)n, err, sizeof err);
    fclose(f);
    T_ASSERT(t != NULL);
    return t;
}

void suite_router(void)
{
    uint8_t *bytes;
    terrain *t = read_terrain(&bytes);
    T_CASE("router channels");
    test_channels();
    T_CASE("router squelch");
    test_squelch();
    T_CASE("router tuning");
    test_tuning();
    T_CASE("router coupling");
    test_coupling();
    T_CASE("router sites");
    test_sites();
    T_CASE("router relay site");
    test_relay_site();
    T_CASE("router interrupted");
    test_interrupted();
    T_CASE("router reused places");
    test_reused();
    T_CASE("router sweep");
    test_sweep();
    T_CASE("router limits");
    test_limits();
    T_CASE("router numbers");
    test_numbers();
    T_CASE("router budget");
    test_budget();
    T_CASE("router next");
    test_next();
    T_CASE("router hf");
    test_hf();
    T_CASE("router bound");
    test_bound();
    T_CASE("router many sites");
    test_many_sites(t);
    T_CASE("router equal frequencies");
    test_equal_frequencies();
    T_CASE("router allowance");
    test_allowance();
    T_CASE("router many relays");
    test_many_relays();
    T_CASE("router restless");
    test_restless();
    T_CASE("router departure");
    test_departure();
    T_CASE("router changed amid a pass");
    test_changed_amid();
    test_coupler_amid();
    T_CASE("router turns");
    test_turns();
    T_CASE("router between ticks");
    test_between_ticks();
    T_CASE("router at the worst");
    test_worst();
    T_CASE("router against the model");
    test_random(t, 42);
    T_CASE("router in a hurry");
    test_chaos(t);
    T_CASE("router without memory");
    test_no_memory();
    if (t)
        terrain_close(t);
    free(bytes);
}

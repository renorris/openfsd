/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Ranging and broadcast benchmark: `make bench`.
 *
 * Builds a synthetic network shaped like a real one (pilots bunched around
 * hub airports and strung along the routes between them, controllers with
 * tower to oceanic visibility ranges, some with secondary centres) and times
 * the packets that dominate an FSD server:
 *
 *   @   pilot position: move, then send to everyone in range (every 5 s)
 *   ^   fast position: send to protocol-101 clients in range (5 Hz near traffic)
 *   %   ATC position: move, then send to everyone in range (every 5 s)
 *   $CQ query to controllers in range
 *
 * "find" rows time the range query alone; "send" rows run route_ranged, which
 * also copies the line into each recipient's output queue (no sockets).
 *
 *   build/bench [pilots] [controllers] [percent of pilots at one event airport]
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fsd/internal.h"

#include "world.h"

/* -DBENCH_OLD builds against the registry API before the hierarchical grid,
 * to compare the two. */
#ifdef BENCH_OLD
#define NEED_ALL 0u
#define NEED_ATC 1u
#define NEED_VELOCITY 2u
#define new_registry() registry_new(50.0 * METERS_PER_NM)
typedef struct {
    unsigned need;
    visit_fn fn;
    void *ctx;
} old_filter;
static void old_visit(session *from, session *to, void *vctx)
{
    old_filter *f = vctx;
    if (f->need == NEED_ATC && !to->is_atc)
        return;
    if (f->need == NEED_VELOCITY && to->proto_rev < FSD_PROTO_REV_VATSIM2022)
        return;
    f->fn(from, to, f->ctx);
}
static void each_in_range(registry *r, session *from, unsigned need, visit_fn fn, void *ctx)
{
    old_filter f;
    f.need = need;
    f.fn = fn;
    f.ctx = ctx;
    registry_each_in_range(r, from, old_visit, &f);
}
static void set_secondary(registry *r, session *s, int idx, double lat, double lon)
{
    (void)r;
    s->sec_valid[idx] = 1;
    s->sec_lat[idx] = lat;
    s->sec_lon[idx] = lon;
}
#else
#define NEED_ALL 0u
#define NEED_ATC REG_ATC
#define NEED_VELOCITY REG_VELOCITY
#define each_in_range registry_each_in_range
#define set_secondary (void)registry_set_secondary
#define new_registry() registry_new()
#endif

typedef struct {
    fsd_server srv;
    session **pilots, **atc;
    size_t n_pilots, n_atc;
    unsigned char *fast; /* pilot i sends fast positions */
} world;

static session *new_session(world *w, const char *prefix, size_t i, int is_atc, int rev)
{
    session *s = calloc(1, sizeof *s);
    char num[8];
    size_t k, n = strlen(prefix);
    if (s == NULL) {
        printf("out of memory\n");
        exit(1);
    }
    memcpy(s->callsign, prefix, n);
    for (k = 0; k < 6; k++) {
        num[5u - k] = (char)('0' + i % 10u);
        i /= 10u;
    }
    memcpy(s->callsign + n, num, 6);
    s->callsign_len = n + 6u;
    s->srv = &w->srv;
    s->state = SESS_ONLINE;
    s->is_atc = (unsigned char)is_atc;
    s->proto_rev = rev;
    s->rating = 1;
#ifdef BENCH_OLD
    s->cell = -1;
#endif
    buf_init(&s->out, 64u * 1024u);
    return s;
}

static void world_build(world *w, size_t n_pilots, size_t n_atc, double event_share)
{
    size_t i;
    memset(w, 0, sizeof *w);
    w->srv.cfg.pilot_range_nm = 50.0;
    w->srv.reg = new_registry();
    w->pilots = calloc(n_pilots ? n_pilots : 1u, sizeof *w->pilots);
    w->atc = calloc(n_atc ? n_atc : 1u, sizeof *w->atc);
    w->fast = calloc(n_pilots ? n_pilots : 1u, 1);
    w->n_pilots = n_pilots;
    w->n_atc = n_atc;
    buf_init(&w->srv.scratch, 8192);

    for (i = 0; i < n_pilots; i++) {
        session *s = new_session(w, "P", i, 0, uniform() < 0.85 ? 101 : 100);
        double lat, lon, u = uniform();
        if (uniform() < event_share) {
            near_hub(&HUBS[0], 0.08, &lat, &lon); /* an event: everyone on one airport */
            w->fast[i] = 1;
        } else if (u < 0.55) {
            near_hub(pick_hub(), 0.35, &lat, &lon); /* terminal area */
            w->fast[i] = uniform() < 0.5;
        } else {
            en_route(&lat, &lon);
        }
        s->range_m = 50.0 * METERS_PER_NM;
        if (registry_add(w->srv.reg, s) != 0) {
            printf("registry_add failed\n");
            exit(1);
        }
        (void)registry_update_position(w->srv.reg, s, lat, lon, s->range_m);
        s->has_position = 1;
        w->pilots[i] = s;
    }
    for (i = 0; i < n_atc; i++) {
        session *s = new_session(w, "A", i, 1, 100);
        const hub *h = pick_hub();
        double lat, lon, range_nm, u = uniform();
        int centres = 0, k;
        near_hub(h, 0.05, &lat, &lon);
        if (u < 0.40) {
            range_nm = 20.0 + uniform() * 30.0; /* delivery, ground, tower */
        } else if (u < 0.65) {
            range_nm = 100.0 + uniform() * 50.0; /* approach */
        } else if (u < 0.85) {
            range_nm = 300.0 + uniform() * 300.0; /* centre */
            centres = uniform() < 0.4 ? 2 : 0;
        } else if (u < 0.88) {
            range_nm = 1500.0; /* oceanic */
        } else {
            range_nm = 100.0 + uniform() * 200.0; /* observer */
        }
        if (registry_add(w->srv.reg, s) != 0) {
            printf("registry_add failed\n");
            exit(1);
        }
        (void)registry_update_position(w->srv.reg, s, lat, lon, range_nm * METERS_PER_NM);
        for (k = 0; k < centres; k++)
            set_secondary(w->srv.reg, s, k, clamp_lat(lat + gauss() * 3.0), wrap_lon(lon + gauss() * 4.0));
        s->has_position = 1;
        w->atc[i] = s;
    }
}

/* ---- measurement ------------------------------------------------------------- */

typedef struct {
    unsigned long hits;
} count_ctx;

static void count_visit(session *from, session *to, void *vctx)
{
    (void)from;
    (void)to;
    ((count_ctx *)vctx)->hits++;
}

/* Empty every output queue, as a flush would. */
static void drain(world *w)
{
    session *s, *next;
#ifdef BENCH_OLD
    for (s = w->srv.dirty; s; s = next) {
        next = s->dirty_next;
#else
    for (s = w->srv.lazy; s; s = next) {
        next = s->flush_next;
#endif
        s->dirty = 0;
        s->overflow = 0;
        buf_reset(&s->out);
    }
#ifdef BENCH_OLD
    w->srv.dirty = NULL;
#else
    w->srv.lazy = NULL;
#endif
}

/* Packets routed between flushes. Keeps each queue to a few kilobytes, so
 * the benchmark's memory stays small however many clients it simulates. */
#define DRAIN_EVERY 16u

static double seconds(clock_t a, clock_t b) { return (double)(b - a) / (double)CLOCKS_PER_SEC; }

static void report(const char *name, unsigned long ops, unsigned long hits, double secs)
{
    printf("  %-34s %9.0f ns/packet  %8.1f recipients", name, ops ? secs * 1e9 / (double)ops : 0.0,
           ops ? (double)hits / (double)ops : 0.0);
    if (hits)
        printf("  %6.1f ns/recipient", secs * 1e9 / (double)hits);
    printf("\n");
}

static void jiggle(session *s, double *lat, double *lon)
{
    *lat = clamp_lat(s->lat + (uniform() - 0.5) * 0.02);
    *lon = wrap_lon(s->lon + (uniform() - 0.5) * 0.02);
}

static const char LINE[] = "@N:EIN123:1200:1:53.42140:-6.27000:35000:450:4290770974:120\r\n";

int main(int argc, char **argv)
{
    size_t n_pilots = argc > 1 ? (size_t)strtoul(argv[1], NULL, 10) : 2000u;
    size_t n_atc = argc > 2 ? (size_t)strtoul(argv[2], NULL, 10) : 300u;
    double event_share = argc > 3 ? strtod(argv[3], NULL) / 100.0 : 0.0;
    world w;
    registry *r;
    count_ctx c;
    clock_t t0, t1;
    unsigned long ops, total_hits = 0;
    size_t i, rep, reps;
    double lat, lon, find_s = 0, send_s = 0;

    hubs_init();
    world_build(&w, n_pilots, n_atc, event_share);
    r = w.srv.reg;
    /* Enough repetitions for a stable figure whatever the size. */
    reps = n_pilots ? 1u + 400000u / n_pilots : 1u;
    printf("%lu pilots, %lu controllers, %.0f%% of pilots at one event airport\n", (unsigned long)n_pilots,
           (unsigned long)n_atc, event_share * 100.0);

    /* @: move, then find everyone in range. */
    c.hits = 0;
    ops = 0;
    t0 = clock();
    for (rep = 0; rep < reps; rep++) {
        for (i = 0; i < n_pilots; i++) {
            session *s = w.pilots[i];
            jiggle(s, &lat, &lon);
            (void)registry_update_position(r, s, lat, lon, s->range_m);
            each_in_range(r, s, NEED_ALL, count_visit, &c);
            ops++;
        }
    }
    t1 = clock();
    report("find  @ pilot position", ops, c.hits, seconds(t0, t1));
    find_s += seconds(t0, t1) / (double)reps;

    /* ^: fast positions go to protocol-101 clients only and do not move the
     * sender in the registry. */
    c.hits = 0;
    ops = 0;
    t0 = clock();
    for (rep = 0; rep < reps; rep++) {
        for (i = 0; i < n_pilots; i++) {
            if (!w.fast[i] || w.pilots[i]->proto_rev < 101)
                continue;
            each_in_range(r, w.pilots[i], NEED_VELOCITY, count_visit, &c);
            ops++;
        }
    }
    t1 = clock();
    report("find  ^ fast position", ops, c.hits, seconds(t0, t1));
    find_s += seconds(t0, t1) / (double)reps * 25.0; /* 5 Hz for 5 s */

    /* %: controllers. */
    c.hits = 0;
    ops = 0;
    t0 = clock();
    for (rep = 0; rep < reps * 4u; rep++) {
        for (i = 0; i < n_atc; i++) {
            session *s = w.atc[i];
            jiggle(s, &lat, &lon);
            (void)registry_update_position(r, s, lat, lon, s->range_m);
            each_in_range(r, s, NEED_ALL, count_visit, &c);
            ops++;
        }
    }
    t1 = clock();
    report("find  % ATC position", ops, c.hits, seconds(t0, t1));
    find_s += seconds(t0, t1) / (double)(reps * 4u);

    /* $CQ to controllers in range, from pilots. */
    c.hits = 0;
    ops = 0;
    t0 = clock();
    for (rep = 0; rep < reps; rep++) {
        for (i = 0; i < n_pilots; i++) {
            each_in_range(r, w.pilots[i], NEED_ATC, count_visit, &c);
            ops++;
        }
    }
    t1 = clock();
    report("find  $CQ to ATC in range", ops, c.hits, seconds(t0, t1));

    /* The same traffic through route_ranged: five seconds of it, with the
     * queues emptied every few packets as the server's flush would. */
    ops = 0;
    t0 = clock();
    for (rep = 0; rep < reps; rep++) {
        int k;
        for (i = 0; i < n_pilots; i++) {
            session *s = w.pilots[i];
            jiggle(s, &lat, &lon);
            (void)registry_update_position(r, s, lat, lon, s->range_m);
            route_ranged(&w.srv, s, TO_ALL, LINE, sizeof LINE - 1u);
            if (++ops % DRAIN_EVERY == 0)
                drain(&w);
        }
        for (k = 0; k < 25; k++) {
            for (i = 0; i < n_pilots; i++) {
                if (!w.fast[i] || w.pilots[i]->proto_rev < 101)
                    continue;
                route_ranged(&w.srv, w.pilots[i], TO_VELOCITY, LINE, sizeof LINE - 1u);
                if (++ops % DRAIN_EVERY == 0)
                    drain(&w);
            }
        }
        for (i = 0; i < n_atc; i++) {
            session *s = w.atc[i];
            jiggle(s, &lat, &lon);
            (void)registry_update_position(r, s, lat, lon, s->range_m);
            route_ranged(&w.srv, s, TO_ALL, LINE, sizeof LINE - 1u);
            if (++ops % DRAIN_EVERY == 0)
                drain(&w);
        }
        drain(&w);
    }
    t1 = clock();
    send_s = seconds(t0, t1) / (double)reps;
    /* Count what that traffic delivered, for a per-recipient figure. */
    c.hits = 0;
    for (i = 0; i < n_pilots; i++) {
        each_in_range(r, w.pilots[i], NEED_ALL, count_visit, &c);
        total_hits += c.hits;
        c.hits = 0;
        if (w.fast[i] && w.pilots[i]->proto_rev >= 101) {
            each_in_range(r, w.pilots[i], NEED_VELOCITY, count_visit, &c);
            total_hits += c.hits * 25u;
            c.hits = 0;
        }
    }
    for (i = 0; i < n_atc; i++) {
        each_in_range(r, w.atc[i], NEED_ALL, count_visit, &c);
        total_hits += c.hits;
        c.hits = 0;
    }
    report("send  all of the above, queued", ops, total_hits * reps, seconds(t0, t1));
    printf("  one second of this traffic: %.3f ms finding recipients, %.3f ms finding and queueing\n",
           find_s / 5.0 * 1e3, send_s / 5.0 * 1e3);
    return 0;
}

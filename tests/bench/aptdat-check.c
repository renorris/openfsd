/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Every airport of an apt.dat through the converter, and whether what came out
 * is what the data has: no errors, every taxi route and every exit from a
 * runway is still there, taxiways that met still meet, stands are kept, and a
 * way leads from each stand to each runway. The data is not ours, so this is
 * run by hand on a copy of one's own:
 *
 *   make build/aptdat-check && build/aptdat-check [-v] [-n EVERY] [-o DIR] apt.dat [ID...]
 *
 * -v: a line for each airport with something to say; -n 10: every tenth;
 * -o: also write the airports named to DIR. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sweatbox/aptdat.h"
#include "sweatbox/aptname.h"
#include "sweatbox/native.h"
#include "sweatbox/sim.h"

typedef struct {
    unsigned long airports, failed, errors, warnings, edges, edges_kept, on_runway, unnamed, unnamed_kept, exits, exits_kept, meets,
        meets_kept, ramps, stands, holds, hold_places, ways, ways_none, ways_lost, plans, plans_none, roundtrip, apt;
} counts;

static unsigned long codes[200];
static int verbose;

static double now(void) { return (double)clock() / CLOCKS_PER_SEC; }
static double ft(sbx_pt a, sbx_pt b) { return sbx_dist_ft(a, b); }

/* A flat map is enough here. */
typedef struct {
    sbx_pt o;
    double kx, ky;
} map;
static void xy(const map *m, sbx_pt p, double *x, double *y)
{
    *x = (p.lon - m->o.lon) * m->kx;
    *y = (p.lat - m->o.lat) * m->ky;
}
static double seg(const map *m, sbx_pt a, sbx_pt b, sbx_pt p)
{
    double ax, ay, bx, by, px, py, t, l;
    xy(m, a, &ax, &ay);
    xy(m, b, &bx, &by);
    xy(m, p, &px, &py);
    l = (bx - ax) * (bx - ax) + (by - ay) * (by - ay);
    t = l > 0 ? ((px - ax) * (bx - ax) + (py - ay) * (by - ay)) / l : 0;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return hypot(ax + t * (bx - ax) - px, ay + t * (by - ay) - py);
}

/* The taxiway a place is on: the first surface of that kind within reach, only parts of `head` if that is >= 0. */
static int on(const sbx_apt *a, const map *m, sbx_kind kind, sbx_pt p, double reach, int head, double *best)
{
    size_t i, k;
    int at = -1;
    *best = reach;
    for (i = 0; i < a->ns; i++) {
        const sbx_surface *s = &a->s[i];
        if (s->kind != kind || (head >= 0 && strcmp(s->name, a->s[head].name) != 0))
            continue;
        for (k = 0; k + 1u < s->npt; k++) {
            double d;
            if (fabs(s->pt[k].lat - p.lat) > 0.08)
                continue;
            d = seg(m, s->pt[k], s->pt[k + 1u], p);
            if (d <= *best) {
                *best = d;
                at = (int)i;
            }
        }
    }
    return at;
}

/* Two names (surfaces x and y with all parts) have points within SBX_JOIN_FT of each other near p. */
static int meet_near(const sbx_apt *a, int x, int y, sbx_pt p, double reach)
{
    size_t i, j, k, l;
    for (i = 0; i < a->ns; i++) {
        if (a->s[i].kind != a->s[x].kind || strcmp(a->s[i].name, a->s[x].name) != 0)
            continue;
        for (k = 0; k < a->s[i].npt; k++) {
            if (ft(a->s[i].pt[k], p) > reach)
                continue;
            for (j = 0; j < a->ns; j++) {
                if (a->s[j].kind != a->s[y].kind || strcmp(a->s[j].name, a->s[y].name) != 0)
                    continue;
                for (l = 0; l < a->s[j].npt; l++)
                    if (ft(a->s[i].pt[k], a->s[j].pt[l]) <= SBX_JOIN_FT)
                        return 1;
            }
        }
    }
    return 0;
}

/* A runway of the data along which both ends of an edge are. */
static int along(const aptdat_airport *d, const map *m, const aptdat_edge *e)
{
    size_t i;
    for (i = 0; i < d->nrw; i++) {
        const aptdat_runway *r = &d->rw[i];
        double half = (double)r->width_m * 3.2808 / 2;
        if (seg(m, r->pt[0], r->pt[1], d->node[e->a].pt) <= half && seg(m, r->pt[0], r->pt[1], d->node[e->b].pt) <= half)
            return (int)i;
    }
    return -1;
}

static uint32_t root(uint32_t *up, uint32_t i)
{
    while (up[i] != i)
        i = up[i] = up[up[i]];
    return i;
}

/* Does the data itself have a way from the stand to the runway? up: which nodes hang together. */
static int data_has(const aptdat_airport *d, const map *m, uint32_t *up, sbx_pt stand, const sbx_surface *rw)
{
    double best = 1e9, x;
    uint32_t from = 0;
    size_t i;
    for (i = 0; i < d->nedge; i++) {
        if (!d->edge[i].runway && along(d, m, &d->edge[i]) < 0 &&
            (x = seg(m, d->node[d->edge[i].a].pt, d->node[d->edge[i].b].pt, stand)) < best) {
            best = x;
            from = root(up, d->edge[i].a);
        }
    }
    for (i = 0; best < 1e9 && i < d->nnode; i++)
        if (root(up, (uint32_t)i) == from && seg(m, rw->pt[0], rw->pt[rw->npt - 1u], d->node[i].pt) <= rw->width_ft / 2)
            return 1;
    return 0;
}

/* From every stand to every runway, over the parts of taxiways, and the route planner on what it finds. */
static void ways(const aptdat_airport *d0, const sbx_apt *a, const map *m, counts *c, char *example, size_t cap)
{
    unsigned char *link = calloc(a->ns * a->ns + 1u, 1);
    int *queue = malloc((a->ns + 1u) * sizeof *queue), *from = malloc((a->ns + 1u) * sizeof *from);
    size_t i, j, k, l;
    uint32_t *up = malloc((d0->nnode + 1u) * sizeof *up);
    if (link == NULL || queue == NULL || from == NULL || up == NULL)
        exit(2);
    for (i = 0; i < d0->nnode; i++)
        up[i] = (uint32_t)i;
    for (i = 0; i < d0->nedge; i++)
        up[root(up, d0->edge[i].a)] = root(up, d0->edge[i].b);
    for (i = 0; i < a->ns; i++)
        for (j = i + 1u; (a->s[i].kind == SBX_TAXIWAY || a->s[i].kind == SBX_RUNWAY) && j < a->ns; j++)
            for (k = 0; (a->s[j].kind == SBX_TAXIWAY || a->s[j].kind == SBX_RUNWAY) && !link[i * a->ns + j] && k < a->s[i].npt; k++)
                for (l = 0; l < a->s[j].npt; l++)
                    if (fabs(a->s[i].pt[k].lat - a->s[j].pt[l].lat) < 0.0004 && ft(a->s[i].pt[k], a->s[j].pt[l]) <= SBX_JOIN_FT) {
                        link[i * a->ns + j] = link[j * a->ns + i] = 1;
                        break;
                    }
    for (i = 0; i < a->ns; i++) {
        double d;
        int start;
        size_t head = 0, tail = 0;
        if (a->s[i].kind != SBX_PARKING)
            continue;
        start = on(a, m, SBX_TAXIWAY, a->s[i].pt[0], 1e9, -1, &d);
        for (j = 0; j < a->ns; j++)
            from[j] = -1;
        if (start >= 0) {
            queue[tail++] = start;
            from[start] = start;
        }
        while (head < tail) {
            int at = queue[head++];
            for (j = 0; j < a->ns; j++)
                if (from[j] < 0 && link[(size_t)at * a->ns + j]) {
                    from[j] = at;
                    queue[tail++] = (int)j;
                }
        }
        for (j = 0; j < a->ns; j++) {
            char path[600], err[200];
            int step[100], ns = 0, at = (int)j;
            sbx_route r;
            size_t o = 0;
            if (a->s[j].kind != SBX_RUNWAY)
                continue;
            c->ways++;
            if (from[at] < 0) {
                c->ways_none++;
                if (!data_has(d0, m, up, a->s[i].pt[0], &a->s[j]))
                    continue;
                c->ways_lost++;
                if (example[0] == '\0')
                    snprintf(example, cap, "%s to %s", a->s[i].name, a->s[j].name);
                continue;
            }
            if ((i + j) % 7u != 0) /* the planner is slower */
                continue;
            for (; ns < 99; at = from[at]) {
                if (ns == 0 || strcmp(a->s[at].name, a->s[step[ns - 1]].name) != 0)
                    step[ns++] = at;
                if (from[at] == at)
                    break;
            }
            path[0] = '\0';
            while (ns > 0 && o + 20u < sizeof path)
                o += (size_t)snprintf(path + o, sizeof path - o, "%s ", a->s[step[--ns]].name);
            err[0] = '\0';
            c->plans++;
            if (sbx_route_plan(a, a->s[i].pt[0], NULL, 0, path, &r, TEXT_ENGLISH, err, sizeof err) != 0) {
                c->plans_none++;
                if (verbose)
                    printf("  %s: stand %s, \"%s\": %s\n", a->icao, a->s[i].name, path, err);
            } else {
                sbx_route_free(&r);
            }
        }
    }
    free(link);
    free(up);
    free(queue);
    free(from);
}

static void one(slice text, const char *dir, counts *all)
{
    aptdat_airport d;
    aptdat_options o;
    sbx_apt a, b;
    sbx_issues notes, check, lost;
    counts c;
    buf out;
    map m;
    size_t i, k;
    char example[80] = "", miss[200] = "";
    double t0 = now(), took;
    memset(&c, 0, sizeof c);
    sbx_issues_init(&notes);
    sbx_issues_init(&check);
    sbx_issues_init(&lost);
    if (aptdat_parse(text, &d) != 0) {
        printf("cannot be parsed: %.60s\n", text.p);
        all->failed++;
        return;
    }
    if (d.nedge == 0 && d.nrw == 0) {
        aptdat_free(&d);
        return;
    }
    all->airports++;
    aptdat_options_init(&o);
    if (aptdat_convert(&d, &o, &a, &notes) != 0) {
        printf("%s %s: %s\n", d.info.id, d.info.name, notes.n ? notes.v[notes.n - 1u].text : "failed");
        all->failed++;
        aptdat_free(&d);
        sbx_issues_free(&notes);
        return;
    }
    took = now() - t0;
    sbx_apt_check(&a, &check);
    c.errors = (unsigned long)check.errors;
    c.warnings = (unsigned long)check.warnings;
    for (i = 0; i < check.n; i++)
        if (check.v[i].severity >= SBX_WARN && check.v[i].code >= 0 && check.v[i].code < 200)
            codes[check.v[i].code]++;
    if (sbx_apt_centre(&a, &m.o) != 0)
        m.o = d.nnode ? d.node[0].pt : d.rw[0].pt[0];
    m.ky = 364000;
    m.kx = 365221 * cos(m.o.lat * 3.14159265358979 / 180);
    for (i = 0; i < d.nedge; i++) {
        const aptdat_edge *e = &d.edge[i];
        sbx_pt mid;
        char name[SBX_NAME_MAX + 1];
        double best;
        int s;
        if (e->runway)
            continue;
        aptname_taxiway(e->name, name);
        mid.lat = (d.node[e->a].pt.lat + d.node[e->b].pt.lat) / 2;
        mid.lon = (d.node[e->a].pt.lon + d.node[e->b].pt.lon) / 2;
        s = on(&a, &m, SBX_TAXIWAY, mid, 6, -1, &best);
        if (s < 0 && along(&d, &m, e) >= 0) {
            c.on_runway++;
        } else if (name[0] == '\0') { /* or "taxiway", "*" */
            c.unnamed++;
            c.unnamed_kept += s >= 0;
        } else {
            c.edges++;
            c.edges_kept += s >= 0;
            if (s < 0 && miss[0] == '\0')
                snprintf(miss, sizeof miss, "edge %s at %.5f,%.5f", e->name, mid.lat, mid.lon);
        }
    }
    /* where an edge of a taxiway and one along a runway have a node in common, or two taxiways have */
    for (i = 0; i < d.nedge; i++) {
        for (k = 0; k < d.nedge; k++) {
            const aptdat_edge *e = &d.edge[i], *g = &d.edge[k];
            uint32_t n = e->a == g->a || e->a == g->b ? e->a : e->b == g->a || e->b == g->b ? e->b : UINT32_MAX;
            sbx_pt mid, mid2;
            double best;
            int s, r;
            if (n == UINT32_MAX || i == k || e->runway || (!g->runway && (k < i || strcmp(e->name, g->name) == 0)))
                continue;
            mid.lat = (d.node[e->a].pt.lat + d.node[e->b].pt.lat) / 2;
            mid.lon = (d.node[e->a].pt.lon + d.node[e->b].pt.lon) / 2;
            s = on(&a, &m, SBX_TAXIWAY, mid, 6, -1, &best);
            if (g->runway) {
                if (s < 0 && along(&d, &m, e) >= 0)
                    continue; /* it is the runway, too */
                r = on(&a, &m, SBX_RUNWAY, d.node[n].pt, 400, -1, &best);
                if (r < 0)
                    continue; /* a runway that is not there */
                c.exits++;
                if (s >= 0 && meet_near(&a, s, r, d.node[n].pt, 350))
                    c.exits_kept++;
                else if (miss[0] == '\0' || miss[0] == 'e')
                    snprintf(miss, sizeof miss, "Exit \"%s\" from %s at %.5f,%.5f", e->name, a.s[r].name, d.node[n].pt.lat,
                             d.node[n].pt.lon);
            } else {
                mid2.lat = (d.node[g->a].pt.lat + d.node[g->b].pt.lat) / 2;
                mid2.lon = (d.node[g->a].pt.lon + d.node[g->b].pt.lon) / 2;
                r = on(&a, &m, SBX_TAXIWAY, mid2, 6, -1, &best);
                if (s < 0 || r < 0)
                    continue; /* counted above */
                c.meets++;
                if (strcmp(a.s[s].name, a.s[r].name) == 0 || meet_near(&a, s, r, d.node[n].pt, 100))
                    c.meets_kept++;
                else if (miss[0] == '\0')
                    snprintf(miss, sizeof miss, "%s and %s at %.5f,%.5f", e->name, g->name, d.node[n].pt.lat, d.node[n].pt.lon);
            }
        }
    }
    c.ramps = d.nramp;
    for (i = 0; i < a.ns; i++) {
        c.stands += a.s[i].kind == SBX_PARKING;
        c.holds += a.s[i].kind == SBX_HOLD;
    }
    ways(&d, &a, &m, &c, example, sizeof example);
    /* there and back */
    buf_init(&out, SBX_FILE_MAX);
    if (sbx_airport_write(&a, &out) != 0 || sbx_airport_read(buf_slice(&out), &b, NULL, NULL) != 0) {
        c.roundtrip++;
    } else {
        c.roundtrip += !sbx_apt_equal(&a, &b);
        sbx_apt_free(&b);
    }
    if (dir != NULL) {
        char name[300];
        FILE *f;
        snprintf(name, sizeof name, "%s/%s.airport.json", dir, a.icao);
        f = fopen(name, "wb");
        if (f == NULL || fwrite(out.p, 1, out.len, f) != out.len || fclose(f) != 0)
            printf("cannot write %s\n", name);
    }
    k = out.len;
    buf_reset(&out);
    sbx_issues_free(&check);
    sbx_issues_init(&check);
    if (sbx_apt_write(&a, &out, &lost) != 0 || sbx_apt_read(buf_slice(&out), &b, &check) != 0) {
        c.apt++;
    } else {
        sbx_apt_check(&b, &check);
        c.apt += check.errors > 0;
        sbx_apt_free(&b);
    }
    buf_free(&out);
    if (verbose || c.errors || c.roundtrip || c.apt || c.exits != c.exits_kept || c.ways_lost || c.edges != c.edges_kept ||
        c.meets != c.meets_kept) {
        printf("%-7s %-24.24s %6.1f ms %4zu kB  %lu errors %lu warnings  edges %lu/%lu (%lu/%lu)  exits %lu/%lu  meets %lu/%lu  stands %lu/%lu "
               "holds %lu  ways %lu, none %lu, lost %lu%s%s%s%s%s%s\n",
               d.info.id, d.info.name, took * 1e3, k / 1024u, c.errors, c.warnings, c.edges_kept, c.edges, c.unnamed_kept, c.unnamed,
               c.exits_kept, c.exits, c.meets_kept, c.meets, c.stands, c.ramps, c.holds, c.ways, c.ways_none, c.ways_lost, c.roundtrip ? "  NOT THE SAME AGAIN" : "",
               c.apt ? "  NO .APT" : "", miss[0] ? "  missing: " : "", miss, example[0] ? "  no way: " : "", example);
        for (i = 0; i < check.n && (verbose || c.errors); i++)
            if (check.v[i].severity == SBX_ERROR || (dir != NULL && check.v[i].severity == SBX_WARN))
                printf("    %s\n", check.v[i].text);
        for (i = 0; i < notes.n && dir != NULL; i++)
            printf("    note: %s\n", notes.v[i].text);
    }
#define SUM(x) all->x += c.x
    SUM(errors); SUM(warnings); SUM(edges); SUM(edges_kept); SUM(on_runway); SUM(unnamed); SUM(unnamed_kept); SUM(exits); SUM(exits_kept);
    SUM(meets); SUM(meets_kept); SUM(ramps); SUM(stands); SUM(holds); SUM(ways); SUM(ways_none); SUM(ways_lost); SUM(plans); SUM(plans_none); SUM(roundtrip);
    SUM(apt);
    sbx_apt_free(&a);
    aptdat_free(&d);
    sbx_issues_free(&notes);
    sbx_issues_free(&check);
    sbx_issues_free(&lost);
}

static char *load(FILE *f, const aptdat_entry *e)
{
    char *t = malloc((size_t)e->len + 1u);
    if (t == NULL || fseek(f, (long)e->off, SEEK_SET) != 0 || fread(t, 1, (size_t)e->len, f) != e->len) {
        fprintf(stderr, "cannot read %s\n", e->id);
        exit(2);
    }
    return t;
}

int main(int argc, char **argv)
{
    static char piece[1 << 20];
    aptdat_index *x = aptdat_index_new(), *y;
    const char *dir = NULL, *file = NULL;
    counts all;
    FILE *f;
    size_t n, i, every = 1;
    double t;
    buf b;
    int k;
    memset(&all, 0, sizeof all);
    for (k = 1; k < argc && file == NULL; k++) {
        if (strcmp(argv[k], "-v") == 0)
            verbose = 1;
        else if (strcmp(argv[k], "-o") == 0 && k + 1 < argc)
            dir = argv[++k];
        else if (strcmp(argv[k], "-n") == 0 && k + 1 < argc)
            every = (size_t)strtoul(argv[++k], NULL, 10);
        else
            file = argv[k];
    }
    if (file == NULL || every == 0 || x == NULL || (f = fopen(file, "rb")) == NULL) {
        fprintf(stderr, "usage: aptdat-check [-v] [-n EVERY] [-o DIR] apt.dat [ID...]\n");
        return 2;
    }
    t = now();
    while ((n = fread(piece, 1, sizeof piece, f)) > 0)
        if (aptdat_index_feed(x, piece, n) != 0)
            return 2;
    if (aptdat_index_done(x) != 0) {
        fprintf(stderr, "%s is not an apt.dat\n", file);
        return 1;
    }
    printf("index: %zu airports, %.1f s\n", aptdat_index_count(x), now() - t);
    buf_init(&b, 64u << 20);
    t = now();
    if (aptdat_index_save(x, aptdat_index_fed(x), 1, &b) != 0 || (y = aptdat_index_load(buf_slice(&b), aptdat_index_fed(x), 1)) == NULL ||
        aptdat_index_count(y) != aptdat_index_count(x)) {
        fprintf(stderr, "the index cannot be kept\n");
        return 1;
    }
    printf("kept: %zu kB, there and back %.0f ms\n", b.len / 1024u, (now() - t) * 1e3);
    buf_free(&b);
    aptdat_index_free(y);
    t = now();
    if (k < argc) {
        for (; k < argc; k++) {
            const aptdat_entry *e = aptdat_index_find(x, argv[k]);
            char *text;
            if (e == NULL) {
                printf("%s: not there\n", argv[k]);
                continue;
            }
            text = load(f, e);
            verbose = 1;
            one(slice_make(text, (size_t)e->len), dir, &all);
            free(text);
        }
    } else {
        for (i = 0; i < aptdat_index_count(x); i += every) {
            const aptdat_entry *e = aptdat_index_at(x, i);
            char *text = load(f, e);
            one(slice_make(text, (size_t)e->len), NULL, &all);
            free(text);
        }
    }
    printf("%lu airports, %lu failed, %.0f s\n", all.airports, all.failed, now() - t);
    printf("check: %lu errors, %lu warnings;", all.errors, all.warnings);
    for (i = 0; i < 200; i++)
        if (codes[i] > 0)
            printf(" code %zu: %lu", i, codes[i]);
    printf("\ntaxi routes: %lu of %lu with a name, %lu of %lu without, %lu are the runway itself\n", all.edges_kept, all.edges, all.unnamed_kept, all.unnamed,
           all.on_runway);
    printf("exits: %lu of %lu; taxiways that meet: %lu of %lu\n", all.exits_kept, all.exits, all.meets_kept, all.meets);
    printf("stands: %lu of %lu; holds: %lu\n", all.stands, all.ramps, all.holds);
    printf("stand to runway: %lu, no way %lu, %lu of them in the data; the planner refused %lu of %lu\n", all.ways, all.ways_none, all.ways_lost, all.plans_none, all.plans);
    printf("not the same after writing and reading: %lu; no .apt: %lu\n", all.roundtrip, all.apt);
    aptdat_index_free(x);
    fclose(f);
    return all.failed + all.errors + all.roundtrip + all.apt > 0;
}

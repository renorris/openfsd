/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A pack of airports against the apt.dat it was made from, both read as the
 * server and the client read them: the same list, the same rows for every
 * airport, and for every EVERY-th one the same airport out of the converter.
 * It also says how long the server takes for the list and for an airport. The data is not in this repository, so this is run by hand:
 *
 *   make build/aptpack-check && build/aptpack-check [-n EVERY] PACK apt.dat
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/airports.h"
#include "sweatbox/native.h"

static const airports_config NO_CONFIG;

static void pass(loop *l, airports *a)
{
    loop_run_once(l, 1);
    airports_threads_tick(a, loop_now_ms());
}

/* The rows as the server gives them, or exit. */
static char *rows_of(loop *l, airports *a, const char *id, size_t *len)
{
    char *t = NULL;
    int rc;
    while ((rc = airports_text(a, id, &t, len)) == 0)
        pass(l, a);
    if (rc != 1) {
        printf("%s: the server says %d\n", id, rc);
        exit(1);
    }
    return t;
}

/* An airport's file, out of its rows. 0, or -1: they do not make one. */
static int convert(slice rows, buf *out)
{
    aptdat_airport d;
    aptdat_options o;
    sbx_issues notes;
    sbx_apt a;
    int rc;
    memset(&notes, 0, sizeof notes);
    if (aptdat_parse(rows, &d) != 0)
        return -1;
    aptdat_options_init(&o);
    rc = aptdat_convert(&d, &o, &a, &notes);
    aptdat_free(&d);
    if (rc != 0)
        return -1;
    rc = sbx_airport_write(&a, out);
    sbx_apt_free(&a);
    return rc;
}

static int same(const aptdat_entry *a, const aptdat_entry *b)
{
    return strcmp(a->id, b->id) == 0 && strcmp(a->icao, b->icao) == 0 && strcmp(a->faa, b->faa) == 0 && strcmp(a->name, b->name) == 0 &&
           a->off == b->off && a->len == b->len && a->lat == b->lat && a->lon == b->lon && a->elev_ft == b->elev_ft &&
           a->kind == b->kind && a->towered == b->towered && a->runways == b->runways && a->taxi_edges == b->taxi_edges &&
           a->ramps == b->ramps;
}

int main(int argc, char **argv)
{
    static char piece[1 << 20];
    unsigned long every = 50, differ = 0, converted = 0, none = 0, twice = 0;
    airports_config c = NO_CONFIG;
    const aptdat_index *got = NULL;
    aptdat_index *want = aptdat_index_new();
    long long t0, list_ms, worst = 0, sum = 0;
    airports_info info;
    loop *l = loop_new();
    workers *w = workers_start(l, 2);
    store *db = store_open(":memory:");
    airports *a;
    size_t n, i;
    FILE *f;
    int rc, at = 1;
    if (argc > 2 && strcmp(argv[1], "-n") == 0) {
        every = strtoul(argv[2], NULL, 10);
        at = 3;
    }
    if (argc != at + 2 || every == 0 || want == NULL || l == NULL || w == NULL || db == NULL || (f = fopen(argv[at + 1], "rb")) == NULL) {
        fprintf(stderr, "usage: aptpack-check [-n EVERY] PACK apt.dat\n");
        return 2;
    }
    c.mode = AIRPORTS_ACCEPTED;
    c.file = argv[at];
    if ((a = airports_new(l, w, db, &c)) == NULL)
        return 2;
    t0 = loop_now_ms();
    while ((rc = airports_index(a, &got)) == 0)
        pass(l, a);
    list_ms = loop_now_ms() - t0;
    airports_get(a, &info);
    if (rc != 1) {
        printf("no list: %d, state %d, why %d\n", rc, info.state, info.why);
        return 1;
    }
    while ((n = fread(piece, 1, sizeof piece, f)) > 0)
        if (aptdat_index_feed(want, piece, n) != 0)
            return 2;
    if (aptdat_index_done(want) != 0)
        return 2;
    printf("%s, %s: %lu airports, the list after %lld ms\n", info.title, info.date, info.airports, list_ms);
    if (aptdat_index_count(want) != aptdat_index_count(got)) {
        printf("the lists have %lu and %lu airports\n", (unsigned long)aptdat_index_count(want), (unsigned long)aptdat_index_count(got));
        return 1;
    }
    for (i = 0; i < aptdat_index_count(want); i++) {
        const aptdat_entry *e = aptdat_index_at(want, i);
        char *own = malloc((size_t)e->len + 1u), *rows;
        long long t = loop_now_ms();
        size_t len;
        if (!same(e, aptdat_index_at(got, i))) {
            printf("%s is not the same in the two lists\n", e->id);
            differ++;
        }
        if (i > 0 && strcmp(aptdat_index_at(want, i - 1u)->id, e->id) == 0) {
            twice++; /* only the first can be asked for */
            free(own);
            continue;
        }
        rows = rows_of(l, a, e->id, &len);
        t = loop_now_ms() - t;
        worst = t > worst ? t : worst;
        sum += t;
        if (own == NULL || fseek(f, (long)e->off, SEEK_SET) != 0 || fread(own, 1, (size_t)e->len, f) != e->len)
            return 2;
        /* before them are the rows from the head of the apt.dat */
        if (len < e->len || memcmp(rows + len - e->len, own, (size_t)e->len) != 0) {
            printf("%s has other rows\n", e->id);
            differ++;
        }
        if (i % every == 0) {
            buf x, y;
            int rx, ry;
            buf_init(&x, SBX_COPY_MAX);
            buf_init(&y, SBX_COPY_MAX);
            rx = convert(slice_make(rows, len), &x);
            ry = convert(slice_make(own, (size_t)e->len), &y);
            if (rx != ry || !slice_eq(buf_slice(&x), buf_slice(&y))) {
                printf("%s converts to another airport (%d, %d)\n", e->id, rx, ry);
                differ++;
            }
            converted += rx == 0;
            none += rx != 0;
            buf_free(&x);
            buf_free(&y);
        }
        free(rows);
        free(own);
    }
    printf("all rows compared, %lu airports converted twice (%lu more have nothing to taxi on), %lu ids are there more than once\n",
           converted, none, twice);
    printf("an airport takes %.2f ms, at most %lld ms\n", (double)sum / (double)i, worst);
    printf("%lu differences\n", differ);
    airports_index_done(a, got);
    airports_stop(a);
    workers_stop(w);
    airports_free(a);
    aptdat_index_free(want);
    store_close(db);
    loop_free(l);
    fclose(f);
    return differ != 0;
}

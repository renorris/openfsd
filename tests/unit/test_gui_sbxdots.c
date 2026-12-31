/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* gui/sbxdots.h: which airports are circles on the map, and which one
 * somebody looks at. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gui/sbxdots.h"
#include "harness.h"
#include "suites.h"

#define RAD (3.14159265358979323846 / 180.0)

static double nm_between(sbx_pt a, sbx_pt b)
{
    const double s = sin((b.lat - a.lat) * RAD / 2.0), t = sin((b.lon - a.lon) * RAD / 2.0);
    return 2.0 * 3440.065 * asin(sqrt(s * s + cos(a.lat * RAD) * cos(b.lat * RAD) * t * t));
}

static void put(buf *b, const char *code, int size, double lat, double lon)
{
    v2_sbx_place p;
    memset(&p, 0, sizeof p);
    snprintf(p.code, sizeof p.code, "%s", code);
    p.size = (uint8_t)size;
    p.lat_e7 = (int32_t)lround(lat * 1e7);
    p.lon_e7 = (int32_t)lround(lon * 1e7);
    T_EQ_INT(v2_sbx_places_put(b, &p), 0);
}

/* Many airports in crowds, those that matter most first. */
#define CROWD 6000
static sdt *crowd(void)
{
    buf b;
    sdt *d;
    unsigned x = 12345, i;
    buf_init(&b, V2_SBX_PLACES_MAX);
    T_EQ_INT(v2_sbx_places_begin(&b), 0);
    for (i = 0; i < CROWD; i++) {
        static const double at[6][2] = {{53.42, -6.27}, {33.9, -118.4}, {0.0, 179.9}, {-0.2, -179.9}, {89.0, 10.0}, {-33.9, 151.2}};
        const double *mid = at[i % 6];
        double r[2];
        char code[8];
        int k;
        for (k = 0; k < 2; k++) {
            x = x * 1103515245u + 12345u;
            r[k] = ((double)((x >> 16) & 1023u) / 1023.0 - 0.5) * 6.0;
        }
        snprintf(code, sizeof code, "A%u", i);
        r[0] = fmin(mid[0] + r[0], 89.9);
        r[1] = mid[1] + r[1];
        put(&b, code, i < 300 ? 3 : i < 1200 ? 2 : i < 3000 ? 1 : 0, r[0], r[1] > 180.0 ? r[1] - 360.0 : r[1] < -180.0 ? r[1] + 360.0 : r[1]);
    }
    d = sdt_new(buf_slice(&b));
    T_ASSERT(d != NULL && sdt_count(d) == CROWD);
    buf_free(&b);
    return d;
}

typedef struct {
    int n;
    struct { int no, size; sbx_pt at; } v[CROWD];
} seen;

static void see(void *ud, const sdt_dot *x)
{
    seen *s = ud;
    s->v[s->n].no = atoi(x->code + 1);
    s->v[s->n].size = x->size;
    s->v[s->n++].at = x->at;
}

static double nearest(const seen *s, int i)
{
    double d = HUGE_VAL;
    int k;
    for (k = 0; k < s->n; k++)
        if (k != i)
            d = fmin(d, nm_between(s->v[k].at, s->v[i].at));
    return d;
}

static void test_room(void)
{
    static const double apart[] = {16.0, 11.3, 8.0, 3.0, 1.0, 0.0};
    static seen was, is;
    static char there[CROWD];
    sdt *d = crowd();
    sbx_pt mid;
    size_t a;
    int i, k, where, least, large;
    if (d == NULL)
        return;
    T_CASE("circles: no two on each other, and whoever is there stays when the map comes nearer");
    for (where = 0; where < 3; where++) {
        mid.lat = where == 0 ? 53.42 : where == 1 ? 0.0 : 89.5;
        mid.lon = where == 0 ? -6.27 : where == 1 ? 180.0 : -100.0; /* also over the date line, and at a pole */
        was.n = 0;
        for (a = 0; a < sizeof apart / sizeof apart[0]; a++) {
            is.n = 0;
            sdt_each(d, mid, 150.0, apart[a], see, &is);
            T_ASSERT(is.n > was.n);
            memset(there, 0, sizeof there);
            for (i = 0; i < is.n; i++) {
                T_ASSERT(!there[is.v[i].no] && nm_between(mid, is.v[i].at) <= 150.01);
                there[is.v[i].no] = 1;
                if (a > 0 || i % 4 == 0)
                    T_ASSERT(nearest(&is, i) >= apart[a] * 0.999);
            }
            for (i = 0; i < was.n; i++)
                T_ASSERT(there[was.v[i].no]);
            was = is;
        }
        T_CASE("circles: all of them from near, and none has gone for nothing");
        is.n = 0;
        sdt_each(d, mid, 150.0, 0.0, see, &is);
        T_ASSERT(is.n >= was.n && (where == 1 ? is.n > 900 : is.n > 300));
        was.n = 0;
        sdt_each(d, mid, 150.0, 8.0, see, &was);
        for (i = 0; i < is.n; i += 3) { /* one that is not there has another one within reach: a step is less than half as wide again */
            double d2 = HUGE_VAL;
            for (k = 0; k < was.n; k++)
                d2 = fmin(d2, nm_between(was.v[k].at, is.v[i].at));
            if (nm_between(mid, is.v[i].at) < 130.0)
                T_ASSERT(d2 <= 8.0 * 1.4143);
        }
        T_CASE("circles: the large ones come first, and lie over the others");
        for (least = 3, i = was.n; i-- > 1;)
            least = was.v[i].size < least ? was.v[i].size : least;
        T_ASSERT(was.n > 1 && least < 3);
        for (k = 0, i = 0; i < was.n; i++)
            k += was.v[i].no < 300;
        for (large = 0, i = 0; i < is.n; i++)
            large += is.v[i].no < 300;
        T_ASSERT(k * is.n > large * was.n); /* they are more of those that have room than of all */
    }
    sdt_free(d);
}

static void test_eye(void)
{
    buf b;
    sdt *d;
    sdt_dot x;
    sbx_pt eye;
    double score, other;
    T_CASE("circles: the airport that somebody looks at");
    buf_init(&b, 4096);
    T_EQ_INT(v2_sbx_places_begin(&b), 0);
    put(&b, "XXDA", 3, 50.0, 10.0);
    put(&b, "XXDB", 2, 50.05, 10.0); /* three miles to the north */
    put(&b, "XXDC", 1, 50.0, 10.02);
    put(&b, "X9", 0, 50.02, 10.0); /* a runway between the two */
    d = sdt_new(buf_slice(&b));
    T_ASSERT(d != NULL);
    eye.lat = 50.018;
    eye.lon = 10.0;
    T_ASSERT(sdt_looks_at(d, eye, 40.0, 3.0, &x, &score) && strcmp(x.code, "XXDA") == 0 && fabs(score - 1.08) < 0.01);
    T_ASSERT(sdt_looks_at(d, eye, 5.0, 3.0, &x, &score) && strcmp(x.code, "X9") == 0); /* from near it is that */
    other = sdt_score(0.5, V2_SBX_PLACE_TOWER, 5.0);
    T_ASSERT(other < score && sdt_score(3.0, V2_SBX_PLACE_TOWER, 5.0) > score);
    eye.lat = 50.045;
    T_ASSERT(sdt_looks_at(d, eye, 40.0, 3.0, &x, &score) && strcmp(x.code, "XXDB") == 0 && fabs(x.at.lat - 50.05) < 1e-4);
    eye.lat = 50.2;
    T_ASSERT(!sdt_looks_at(d, eye, 40.0, 3.0, &x, &score) && score == HUGE_VAL);
    T_ASSERT(sdt_looks_at(d, eye, 40.0, 10.0, &x, &score));
    sdt_free(d);

    T_CASE("circles: a list with nothing in it, and what is no list");
    b.len = 1;
    d = sdt_new(buf_slice(&b));
    T_ASSERT(d != NULL && sdt_count(d) == 0 && !sdt_looks_at(d, eye, 40.0, 10.0, &x, &score));
    {
        static seen is;
        is.n = 0;
        sdt_each(d, eye, 1000.0, 1.0, see, &is);
        T_EQ_INT(is.n, 0);
    }
    sdt_free(d);
    T_ASSERT(sdt_new(slice_make("", 0)) == NULL && sdt_new(slice_make("\x02", 1)) == NULL && sdt_new(slice_make("\x01\x04XX", 4)) == NULL);
    sdt_free(NULL);
    buf_free(&b);
}

void suite_gui_sbxdots(void)
{
    test_room();
    test_eye();
}

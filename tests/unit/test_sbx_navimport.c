/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Navigation data as X-Plane has it and as ARINC 424 has it (sweatbox/navxp.h,
 * nav424.h, navcode.h), with an invented piece of the world in both formats
 * (tests/fixtures/sweatbox/nav/gen.py). Both have to become the same set, the
 * one that gen.py says; then what is wrong, cut off or hostile. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"
#include "sweatbox/nav424.h"
#include "sweatbox/navxp.h"

#define DIR "tests/fixtures/sweatbox/nav/"
#define N(a) (sizeof(a) / sizeof((a)[0]))

static char *slurp(const char *name, size_t *n)
{
    char path[200], *p = NULL;
    FILE *f;
    long len;
    snprintf(path, sizeof path, DIR "%s", name);
    f = fopen(path, "rb");
    T_ASSERT(f != NULL);
    *n = 0;
    if (f == NULL)
        return calloc(1, 1);
    if (fseek(f, 0, SEEK_END) == 0 && (len = ftell(f)) >= 0 && fseek(f, 0, SEEK_SET) == 0 && (p = malloc((size_t)len + 1u)) != NULL) {
        *n = fread(p, 1, (size_t)len, f);
        p[*n] = '\0';
    }
    fclose(f);
    return p;
}

/* ---- fields ------------------------------------------------------------------------ */

static void test_numbers(void)
{
    static const struct {
        const char *s;
        int r;
        double v;
    } num[] = {{"0088", 1, 8.8}, {" 12 ", 1, 1.2}, {"-0315", 1, -31.5}, {"    ", 0, 0}, {"", 0, 0}, {"1A", -1, 0}, {"1 2", -1, 0}, {"99999999999", -1, 0}, {"--1", -1, 0}},
      alt[] = {{"05000", 1, 5000}, {"FL250", 1, 25000}, {"-0020", 1, -20}, {"     ", 0, 0}, {"UNKNN", 0, 0}, {"UNLTD", 0, 0}, {"GND", 0, 0}, {"FL", -1, 0}, {"FL-10", -1, 0}, {"FL9999", -1, 0},
               {"99999", 1, 99999}, {"-9000", -1, 0}, {"5OOO", -1, 0}},
      crs[] = {{"0905", 1, 90.5}, {"090T", 2, 90}, {"3600", 1, 360}, {"3601", -1, 0}, {"361T", -1, 0}, {"T", -1, 0}, {"    ", 0, 0}, {"-010", -1, 0}},
      dist[] = {{"0070", 1, 7.0}, {"T010", 2, 1.0}, {"    ", 0, 0}, {"T", -1, 0}, {"-070", -1, 0}, {"X010", -1, 0}},
      rnp[] = {{"302", 1, 0.3}, {"010", 1, 1.0}, {"100", 1, 10.0}, {"999", 1, 99e-9}, {"   ", 0, 0}, {"30", -1, 0}, {"3 2", -1, 0}, {"0100", -1, 0}},
      var[] = {{"W0055", 1, -5.5}, {"E0120", 1, 12.0}, {"T0000", 1, 0}, {"G0100", 1, 0}, {"     ", 0, 0}, {"W1801", -1, 0}, {"0120", -1, 0}, {"E", -1, 0}, {"E-010", -1, 0}};
    size_t i;
    T_CASE("navigation data: numbers");
    for (i = 0; i < N(num); i++) {
        double v = 0;
        T_EQ_INT(navc_number(slice_cstr(num[i].s), 10.0, &v), num[i].r);
        T_ASSERT(num[i].r != 1 || fabs(v - num[i].v) < 1e-9);
    }
    for (i = 0; i < N(alt); i++) {
        int32_t v = 0;
        T_EQ_INT(navc_altitude(slice_cstr(alt[i].s), &v), alt[i].r);
        T_EQ_INT(v, alt[i].v);
    }
    for (i = 0; i < N(crs) + N(dist); i++) { /* 2: with the letter */
        int second = i >= N(crs), t = 0, r;
        double v = 0, want = second ? dist[i - N(crs)].v : crs[i].v;
        int rc = second ? dist[i - N(crs)].r : crs[i].r;
        r = second ? navc_distance(slice_cstr(dist[i - N(crs)].s), &v, &t) : navc_course(slice_cstr(crs[i].s), &v, &t);
        T_EQ_INT(r == 1 && t ? 2 : r, rc);
        T_ASSERT(fabs(v - want) < 1e-9);
    }
    for (i = 0; i < N(rnp); i++) {
        double v = 0;
        T_EQ_INT(navc_rnp(slice_cstr(rnp[i].s), &v), rnp[i].r);
        T_ASSERT(fabs(v - rnp[i].v) < 1e-12);
    }
    for (i = 0; i < N(var); i++) {
        double v = 0;
        T_EQ_INT(navc_variation(slice_cstr(var[i].s), &v), var[i].r);
        T_ASSERT(fabs(v - var[i].v) < 1e-9);
    }
}

static void test_places(void)
{
    static const struct {
        const char *lat, *lon;
        int r;
        double la, lo;
    } at[] = {{"N12304500", "W001023000", 1, 12.5125, -1.041666666667}, {"S90000000", "E180000000", 1, -90, 180}, {"N00000001", "E000000001", 1, 1 / 360000.0, 1 / 360000.0},
              {"         ", "          ", 0, 0, 0}, {"", "", 0, 0, 0}, {"N90000001", "E000000000", -1, 0, 0}, {"N12604500", "W001023000", -1, 0, 0}, {"N12306000", "W001023000", -1, 0, 0},
              {"X12304500", "W001023000", -1, 0, 0}, {"N1230450", "W001023000", -1, 0, 0}, {"N12304500", "W00102300", -1, 0, 0}, {"N12304500", "          ", -1, 0, 0},
              {"N1230450A", "W001023000", -1, 0, 0}, {"N12304500", "W181000000", -1, 0, 0}, {"N12-04500", "W001023000", -1, 0, 0}};
    static const struct {
        const char *s, *id, *other;
    } rw[] = {{"RW28L", "28L", "10R"}, {"28L ", "28L", "10R"}, {"RW28B", "28B", "10B"}, {"RW09 ", "09", "27"}, {"RW18C", "18C", "36C"}, {"36", "36", "18"}, {"RW01T", "01T", "19T"},
              {"ALL", "", ""}, {"RW00", "", ""}, {"RW37", "", ""}, {"RW9", "", ""}, {"RW28LX", "", ""}, {"RW280", "", ""}, {"", "", ""}, {"N", "", ""}};
    size_t i;
    char z[8], t[4];
    sbx_navb_ref r;
    T_CASE("navigation data: places, names, runways");
    for (i = 0; i < N(at); i++) {
        sbx_pt p = {0, 0};
        if (navc_place(slice_cstr(at[i].lat), slice_cstr(at[i].lon), &p) != at[i].r)
            t_fail(__FILE__, __LINE__, "\"%s\" \"%s\" is not %d", at[i].lat, at[i].lon, at[i].r);
        T_ASSERT(fabs(p.lat - at[i].la) < 1e-9 && fabs(p.lon - at[i].lo) < 1e-9);
    }
    for (i = 0; i < N(rw); i++) {
        T_EQ_INT(navc_runway(slice_cstr(rw[i].s), t), rw[i].id[0] ? 1 : -1);
        T_EQ_STR(t, rw[i].id);
        if (rw[i].id[0]) {
            navc_opposite(rw[i].id, t);
            T_EQ_STR(t, rw[i].other);
        }
    }
    T_EQ_INT(navc_name(slice_cstr(" AB-12 "), z, sizeof z), 1);
    T_EQ_STR(z, "AB-12");
    T_EQ_INT(navc_name(slice_cstr("       "), z, sizeof z), 0);
    T_EQ_INT(navc_name(slice_cstr("ABCDEFG"), z, sizeof z), 1);
    T_EQ_INT(navc_name(slice_cstr("ABCDEFGH"), z, sizeof z), -1);
    T_EQ_INT(navc_name(slice_cstr("abc"), z, sizeof z), -1);
    T_EQ_INT(navc_name(slice_cstr("A/B"), z, sizeof z), -1);
    T_EQ_INT(navc_name(slice_make("A\0B", 3), z, sizeof z), -1);
    navc_text(slice_cstr("  A\tlong\x01 name\xc3\xa9 "), z, sizeof z);
    T_EQ_STR(z, "A long");
    /* what a name is, by its section: it is the airport's own or not */
    T_EQ_INT(navc_ref(slice_cstr("XDB "), slice_cstr("XX"), 'D', ' ', "XXDB", &r), 1);
    T_ASSERT(r.kind == SBX_NV_VOR && strcmp(r.id, "XDB") == 0 && strcmp(r.region, "XX") == 0 && strcmp(r.apt, "XXDB") == 0);
    T_ASSERT(navc_ref(slice_cstr("XB"), slice_cstr("XX"), 'D', 'B', "XXDB", &r) == 1 && r.kind == SBX_NV_NDB && r.apt[0] == '\0');
    T_ASSERT(navc_ref(slice_cstr("XB"), slice_cstr("XX"), 'P', 'N', "XXDB", &r) == 1 && r.kind == SBX_NV_NDB && r.apt[0] != '\0');
    T_ASSERT(navc_ref(slice_cstr("QUMIX"), slice_cstr("XX"), 'E', 'A', "XXDB", &r) == 1 && r.kind == SBX_NV_FIX && r.apt[0] == '\0');
    T_ASSERT(navc_ref(slice_cstr("QX701"), slice_cstr("XX"), 'P', 'C', "XXDB", &r) == 1 && r.kind == SBX_NV_FIX && r.apt[0] != '\0');
    T_ASSERT(navc_ref(slice_cstr("RW28L"), slice_cstr("XX"), 'P', 'G', "XXDB", &r) == 1 && r.kind == SBX_NV_RUNWAY && strcmp(r.id, "28L") == 0);
    T_ASSERT(navc_ref(slice_cstr("IXL"), slice_cstr("XX"), 'P', 'I', "XXDB", &r) == 1 && r.kind == SBX_NV_LOC);
    T_ASSERT(navc_ref(slice_cstr("XXDB"), slice_cstr("XX"), 'P', 'A', "XXDB", &r) == 1 && r.kind == SBX_NV_AIRPORT);
    T_ASSERT(navc_ref(slice_cstr("GXL"), slice_cstr("XX"), 'P', 'T', "XXDB", &r) == 1 && r.kind == SBX_NV_GLS);
    T_EQ_INT(navc_ref(slice_cstr("     "), slice_cstr("  "), ' ', ' ', "XXDB", &r), 0);
    T_EQ_INT(navc_ref(slice_cstr("QUMIX"), slice_cstr("XX"), 'E', 'R', "XXDB", &r), -1);
    T_EQ_INT(navc_ref(slice_cstr("QUMIX"), slice_cstr("XX"), 'U', 'C', "XXDB", &r), -1);
    T_EQ_INT(navc_ref(slice_cstr("QUMIX"), slice_cstr("XXX"), 'E', 'A', "XXDB", &r), -1);
    T_EQ_INT(navc_ref(slice_cstr("GRASS"), slice_cstr("XX"), 'P', 'G', "XXDB", &r), -1);
}

static void test_cycles(void)
{
    static const struct {
        const char *c, *from, *to;
    } t[] = {{"2001", "2020-01-02", "2020-01-29"}, {"2014", "2020-12-31", "2021-01-27"}, {"2101", "2021-01-28", "2021-02-24"}, {"2601", "2026-01-22", "2026-02-18"},
             {"2401", "2024-01-25", "2024-02-21"}, {"2402", "2024-02-22", "2024-03-20"}, {"1901", "2019-01-03", "2019-01-30"}, {"2114", "", ""}, {"2600", "", ""}, {"2699", "", ""},
             {"260", "", ""}, {"26011", "", ""}, {"26A1", "", ""}, {"", "", ""}};
    size_t i;
    char from[12], to[12];
    T_CASE("navigation data: the days of a cycle");
    for (i = 0; i < N(t); i++) {
        T_EQ_INT(navc_cycle(t[i].c, from, to), t[i].from[0] ? 0 : -1);
        T_EQ_STR(from, t[i].from);
        T_EQ_STR(to, t[i].to);
    }
    T_ASSERT(fabs(navc_year("2601") - 2026.06) < 0.01);
}

typedef struct {
    char z[400];
    size_t lines, longs;
} heard;

static int hear(void *ud, slice s)
{
    heard *h = ud;
    size_t n = strlen(h->z);
    h->lines++;
    if (s.p == NULL)
        h->longs++;
    else if (s.n < 20u)
        snprintf(h->z + n, sizeof h->z - n, "%.*s|", (int)s.n, s.p);
    return slice_eq_cstr(s, "stop") ? 7 : 0;
}

static void test_lines(void)
{
    static const char text[] = "one\r\n\ntwo\nthree";
    size_t step, i;
    char *big = malloc(5000);
    heard h;
    navc_lines *l = calloc(1, sizeof *l);
    T_CASE("navigation data: lines in pieces of any size");
    for (step = 1; step < sizeof text; step++) {
        memset(&h, 0, sizeof h);
        for (i = 0; i < sizeof text - 1u; i += step)
            T_EQ_INT(navc_feed(l, text + i, sizeof text - 1u - i < step ? sizeof text - 1u - i : step, hear, &h), 0);
        T_EQ_INT(navc_last(l, hear, &h), 0);
        T_EQ_STR(h.z, "one||two|three|");
    }
    /* a line that is too long is one line, and the next one is whole */
    memset(big, 'x', 5000);
    big[4990] = '\n';
    memcpy(big + 4991, "after\n", 6);
    for (step = 1; step < 5000; step = step * 3u + 1u) {
        memset(&h, 0, sizeof h);
        for (i = 0; i < 4997; i += step)
            (void)navc_feed(l, big + i, 4997 - i < step ? 4997 - i : step, hear, &h);
        T_EQ_INT(navc_last(l, hear, &h), 0);
        T_EQ_INT(h.longs, 1);
        T_EQ_STR(h.z, "after|");
    }
    memset(&h, 0, sizeof h);
    T_EQ_INT(navc_feed(l, "a\nstop\nb\n", 9, hear, &h), 7);
    T_EQ_STR(h.z, "a|stop|");
    free(l);
    free(big);
}

/* ---- both formats against expected.txt --------------------------------------------------- */

static int feed_xp(sbx_navxp *x, int file, const char *p, size_t n, size_t step)
{
    size_t i;
    int r = 0;
    for (i = 0; i < n && r == 0; i += step)
        r = sbx_navxp_feed(x, file, p + i, n - i < step ? n - i : step);
    return r != 0 ? r : sbx_navxp_end(x, file);
}

static sbx_navxp *world_xp(sbx_navb *b, size_t step, int without)
{
    sbx_navxp *x = sbx_navxp_new(b);
    char name[60];
    int i;
    for (i = 0; i < SBX_NAVXP_FILES; i++) {
        size_t n;
        char *p;
        if (i == without)
            continue;
        snprintf(name, sizeof name, "xplane/%s", sbx_navxp_name[i]);
        p = slurp(name, &n);
        T_EQ_INT(feed_xp(x, i, p, n, step), 0);
        free(p);
    }
    return x;
}

static int airport_xp(sbx_navxp *x, const char *icao)
{
    char name[60], *p;
    size_t n;
    int r;
    snprintf(name, sizeof name, "xplane/CIFP/%s.dat", icao);
    p = slurp(name, &n);
    r = sbx_navxp_airport(x, icao, slice_make(p, n));
    free(p);
    return r;
}

static const sbx_nav *cut(sbx_navb *b, const char *icao, size_t *issues)
{
    const sbx_nav *n = NULL;
    sbx_issues is;
    sbx_navb_cut c;
    char err[400] = "";
    size_t i;
    sbx_issues_init(&is);
    memset(&c, 0, sizeof c);
    c.icao = icao;
    T_EQ_INT(sbx_navb_make(b, &c, &n, &is, TEXT_ENGLISH, err, sizeof err), 0);
    T_EQ_STR(err, "");
    if (issues != NULL)
        *issues = is.n;
    else
        for (i = 0; i < is.n; i++)
            T_EQ_STR(is.v[i].text, "");
    sbx_issues_free(&is);
    return n;
}

typedef struct {
    char *p;
    size_t n, cap;
} text;

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static void add(text *t, const char *fmt, ...)
{
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(t->p + t->n, t->cap - t->n, fmt, ap);
    va_end(ap);
    if (n > 0 && (size_t)n < t->cap - t->n)
        t->n += (size_t)n;
}

static const char *ref(const sbx_nav *n, uint32_t i, char z[16])
{
    const sbx_nav_pt *p = sbx_nav_point(n, i);
    if (p == NULL)
        snprintf(z, 16, "-");
    else
        snprintf(z, 16, "%s/%d", p->id, p->kind);
    return z;
}

static void opt(text *t, const char *before, float v, const char *after)
{
    if (v < 0)
        add(t, "%s-", before);
    else
        add(t, "%s%.1f%s", before, (double)v, after);
}

static void dump_point(text *t, const sbx_nav_pt *p)
{
    double v = (double)p->var, c = sbx_norm360((double)p->course + v);
    add(t, "point %s %d %s %.5f %.5f ", p->id, p->kind, p->apt[0] ? p->apt : "-", p->pos.lat, p->pos.lon);
    switch (p->kind) {
    case SBX_NV_VOR: add(t, "%u dme%d var%.1f elev%.0f", (unsigned)p->khz, p->has_dme, v, (double)p->elev_ft); break;
    case SBX_NV_DME: add(t, "%u dme%d elev%.0f", (unsigned)p->khz, p->has_dme, (double)p->elev_ft); break;
    case SBX_NV_NDB: add(t, "%u", (unsigned)p->khz); break;
    case SBX_NV_LOC:
        T_EQ_INT(p->has_gs, p->gs > 0);
        add(t, "%u dme%d crs%.1f var%.1f gs%.2f elev%.0f", (unsigned)p->khz, p->has_dme, (double)p->course, v, (double)p->gs, (double)p->elev_ft);
        break;
    case SBX_NV_AIRPORT: add(t, "elev%.0f ta%d tl%d", (double)p->elev_ft, (int)p->trans_alt, (int)p->trans_level); break;
    case SBX_NV_RUNWAY:
        add(t, "true%.0f elev%.0f tch%.0f length%.0f", c, (double)p->elev_ft, (double)p->tch_ft, floor((double)p->length_ft / 100.0 + 0.5) * 100.0);
        break;
    default: add(t, "-"); break;
    }
    add(t, " |%s\n", p->kind == SBX_NV_AIRPORT ? "" : p->name); /* X-Plane does not have the names of airports */
}

static void dump_leg(text *t, const sbx_nav *n, const sbx_nav_leg *l)
{
    static const char term[] = "??IFTFCFDFFAFCFDFMCACDCICRRFAFVAVDVIVMVRPIHAHFHM";
    static const char *const alts[] = {"-", "at", "above", "below", "between", "glide"}, *const spds[] = {"-", "at", "most", "least"};
    static const struct {
        unsigned bit;
        const char *name;
    } flag[] = {{SBX_NL_OVERFLY, "over"}, {SBX_NL_IAF, "iaf"}, {SBX_NL_IF, "if"}, {SBX_NL_FAF, "faf"}, {SBX_NL_MAP, "map"}, {SBX_NL_MISSED, "missed"}, {SBX_NL_TRUE, "true"}, {SBX_NL_STEP, "step"}};
    char a[16], b[16];
    size_t i, k = 0;
    add(t, "  %.2s %s rec %s", term + 2 * l->term, ref(n, l->fix, a), ref(n, l->rec, b));
    opt(t, " ", l->theta, "");
    opt(t, " ", l->rho, "");
    add(t, " center %s %.1f turn%c", ref(n, l->center, a), (double)l->radius, l->turn ? l->turn : '-');
    opt(t, " crs ", l->course, "");
    opt(t, " dist ", l->dist, l->flags & SBX_NL_MINUTES ? "min" : "");
    add(t, " alt %s %d %d spd %s", alts[l->alt], (int)l->alt1, (int)l->alt2, spds[l->spd]);
    if (l->spd)
        add(t, " %d", (int)l->kt);
    add(t, " vpa %.2f rnp %.3f ", (double)l->vangle, (double)l->rnp);
    for (i = 0; i < N(flag); i++)
        if (l->flags & flag[i].bit)
            add(t, "%s%s", k++ ? "," : "", flag[i].name);
    add(t, "%s\n", k ? "" : "-");
}

/* The set as gen.py writes it. */
static void dump(const sbx_nav *n, text *t)
{
    static const char *const airports[] = {"XXDB", "XXNB"};
    sbx_nav_about a;
    const sbx_nav_hold *h;
    size_t i, k, m;
    int la, lo;
    sbx_nav_get_about(n, &a);
    add(t, "about %s %s %s\n", a.cycle, a.from, a.to);
    for (i = 0; i < sbx_nav_points(n); i++)
        dump_point(t, sbx_nav_point(n, (uint32_t)i));
    for (i = 0; i < sbx_nav_airways(n); i++) { /* from the end where gen.py begins */
        const sbx_nav_airway *w = sbx_nav_airway_at(n, i);
        int back = strcmp(sbx_nav_point(n, w->p[0].pt)->id, strcmp(w->id, "Q10") == 0 ? "TEVQA" : "BANQX") != 0;
        add(t, "airway %s", w->id);
        for (k = 0; k < w->n; k++) {
            const sbx_nav_awpt *p = &w->p[back ? w->n - 1u - k : k], *piece = back && k + 1u < w->n ? p - 1 : p;
            add(t, " %s", sbx_nav_point(n, p->pt)->id);
            if (k + 1u < w->n)
                add(t, " %d %d %d", (int)piece->min_ft, (int)piece->max_ft, piece->dir != 0 && back ? 3 - piece->dir : piece->dir);
        }
        add(t, " end\n");
    }
    m = sbx_nav_holds(n, &h);
    for (i = 0; i < m; i++)
        add(t, "hold %s %.1f %c %.1f %.1f %d %d %d\n", sbx_nav_point(n, h[i].fix)->id, (double)h[i].inbound, h[i].turn, (double)h[i].minutes, (double)h[i].miles,
            (int)h[i].min_ft, (int)h[i].max_ft, (int)h[i].kt);
    for (la = 49; la < 58; la++)
        for (lo = -20; lo < 0; lo++) {
            sbx_pt p;
            p.lat = la + 0.5;
            p.lon = lo + 0.5;
            if (sbx_nav_mora_ft(n, p) != 0)
                add(t, "mora %d %d %d\n", la, lo, sbx_nav_mora_ft(n, p));
        }
    for (k = 0; k < N(airports); k++) {
        const sbx_nav_route *r;
        m = sbx_nav_routes(n, airports[k], &r);
        for (i = 0; i < m; i++) {
            size_t j;
            add(t, "route %s %d %s %d %s type%c runway%s\n", airports[k], r[i].kind, r[i].id, r[i].part, r[i].trans[0] ? r[i].trans : "-",
                r[i].type ? r[i].type : '-', r[i].rwy[0] ? r[i].rwy : "-");
            for (j = 0; j < r[i].nleg; j++)
                dump_leg(t, n, &r[i].leg[j]);
        }
    }
}

/* so many miles on a magnetic bearing */
static sbx_pt off(double lat, double lon, double mag, double nm)
{
    sbx_pt p;
    p.lat = lat;
    p.lon = lon;
    return sbx_offset(p, sbx_norm360(mag - 3.0), nm);
}

static void dump_spaces(text *t, const sbx_nav *n)
{
    static const double far[] = {5, 20, 40};
    const sbx_nav_space *a;
    size_t i, k, m = sbx_nav_spaces(n, &a);
    int crs;
    for (i = 0; i < m; i++) {
        add(t, "space %c %s %d %d ", "?ABCDZ"[a[i].kind], a[i].ground ? "ground" : "above", (int)a[i].low_ft, (int)a[i].high_ft);
        for (k = 0; k < N(far); k++)
            for (crs = 20; crs < 380; crs += 45)
                add(t, "%d", sbx_nav_space_has(&a[i], off(52.5, -14.25, crs, far[k])));
        add(t, "%d\n", sbx_nav_space_has(&a[i], off(52.5, -14.25, 208, 40)));
    }
}

static void compare(const sbx_nav *n, int spaces)
{
    size_t len, lines = 0;
    char *want = slurp("expected.txt", &len);
    slice w = slice_make(want, len), g, a, b;
    text t;
    t.cap = 1u << 20;
    t.n = 0;
    t.p = malloc(t.cap);
    t.p[0] = '\0';
    if (n != NULL) {
        dump(n, &t);
        dump_spaces(&t, n);
    }
    g = slice_make(t.p, t.n);
    for (; slice_next_line(&w, &a); lines++) {
        char z[300];
        if (!spaces && a.n > 6 && memcmp(a.p, "space ", 6) == 0) /* these records have none */
            continue;
        if (!slice_next_line(&g, &b))
            b = slice_cstr("");
        snprintf(z, sizeof z, "%.*s", (int)(a.n < 299u ? a.n : 299u), a.p);
        T_EQ_SLICE(b, z);
    }
    T_ASSERT(lines > 100);
    T_EQ_INT(g.n, 0);
    free(t.p);
    free(want);
}

static void none_left(const sbx_nav_got *g, size_t code, size_t helicopter)
{
    int i;
    for (i = 0; i < SBX_NG_COUNT; i++)
        T_EQ_INT(g->left[i], i == SBX_NG_CODE ? code : i == SBX_NG_HELICOPTER ? helicopter : 0);
}

static void test_xplane(void)
{
    static const size_t steps[] = {1u << 20, 1, 77, 4096};
    size_t i;
    T_CASE("navigation data: X-Plane's files");
    for (i = 0; i < N(steps); i++) {
        sbx_navb *b = sbx_navb_new();
        sbx_navxp *x = world_xp(b, steps[i], -1);
        const sbx_nav *n;
        char names[8][5];
        sbx_navxp_about a;
        T_EQ_INT(sbx_navxp_near(x, "XXDB", 100, names, 8), 1); /* not the one 700 miles away */
        T_EQ_STR(names[0], "XXNB");
        T_EQ_INT(sbx_navxp_near(x, "XXDB", 30, names, 8), 0);
        T_EQ_INT(sbx_navxp_near(x, "XXDB", 1000, names, 8), 2);
        T_EQ_INT(sbx_navxp_near(x, "XXDB", 1000, names, 1), 1);
        T_EQ_INT(sbx_navxp_near(x, "ZZZZ", 1000, names, 8), 0);
        T_ASSERT(!sbx_navxp_has(x, "XXDB"));
        T_EQ_INT(airport_xp(x, "XXDB"), 1);
        T_ASSERT(sbx_navxp_has(x, "XXDB") && !sbx_navxp_has(x, "XXNB"));
        T_EQ_INT(airport_xp(x, "XXNB"), 1);
        T_EQ_INT(sbx_navxp_airport(x, "XXDB", slice_cstr("")), 1); /* again: nothing happens */
        T_EQ_INT(sbx_navxp_airport(x, "ZZZZ", slice_cstr("")), 0);
        T_EQ_INT(sbx_navxp_airport(x, "../X", slice_cstr("")), 0);
        T_EQ_INT(sbx_navxp_done(x), 0);
        sbx_navxp_get_about(x, &a);
        T_EQ_STR(a.source, "X-Plane 12");
        T_EQ_STR(a.cycle, "2601");
        T_EQ_INT(sbx_navxp_got(x)->airports, 3);
        none_left(sbx_navxp_got(x), 1, 2); /* the departure with an engine out; HSID, and an approach for helicopters */
        T_EQ_INT(sbx_navxp_got(x)->spaces, 8);
        n = cut(b, "XXDB", NULL);
        compare(n, 1);
        sbx_nav_drop(n);
        sbx_navxp_free(x);
        sbx_navb_free(b);
    }
}

static void test_arinc(void)
{
    static const size_t steps[] = {1u << 20, 1, 133, 1000};
    size_t len, i, k, issues;
    char *p = slurp("arinc424.txt", &len);
    T_CASE("navigation data: ARINC 424 records");
    T_EQ_INT(sbx_nav424_is(slice_make(p, len)), 1);
    T_EQ_INT(sbx_nav424_is(slice_make(p, 5000)), 1);       /* only its beginning, cut in a line */
    T_EQ_INT(sbx_nav424_is(slice_make(p + 134, len - 134)), 1); /* without a header */
    T_EQ_INT(sbx_nav424_is(slice_cstr("")), 0);
    T_EQ_INT(sbx_nav424_is(slice_cstr("Some text\nof somebody's\n")), 0);
    for (i = 0; i < N(steps); i++) {
        sbx_navb *b = sbx_navb_new();
        sbx_nav424 *x = sbx_nav424_new(b);
        const sbx_nav *n;
        size_t from = i == 3 ? 134 : 0; /* once without its header: the cycle is in the records too */
        for (k = from; k < len; k += steps[i])
            T_EQ_INT(sbx_nav424_feed(x, p + k, len - k < steps[i] ? len - k : steps[i]), 0);
        T_EQ_INT(sbx_nav424_end(x), 0);
        T_EQ_STR(sbx_nav424_cycle(x), "2601");
        none_left(sbx_nav424_got(x), 1, 1);
        n = cut(b, "XXDB", &issues);
        T_EQ_INT(issues, 1); /* airspaces are not in there */
        compare(n, 0);
        sbx_nav_drop(n);
        sbx_nav424_free(x);
        sbx_navb_free(b);
    }
    free(p);
}

/* Version 11: no list of airports, and files that say 1100. */
static void test_xplane_11(void)
{
    sbx_navb *b = sbx_navb_new();
    sbx_navxp *x = sbx_navxp_new(b);
    static const char fix[] = "I\n1101 Version - data cycle 2601, build 1, metadata X, Navigraph\n\n"
                              " 52.100000000   -14.000000000  AAAAA ENRT XX 4530263\n 52.400000000   -14.300000000  TTTTT XXDB XX 4530263\n"
                              " 52.200000000   -14.500000000  BBBBB XXNB XX 4530263\n 40.000000000   10.000000000  CCCCC XXFA XX 4530263\n99\n 52.1 -14.0 AFTER ENRT XX 1\n";
    static const char nav[] = "I\n1150 Version - data cycle 2601, build 1, metadata X\n\n"
                              "3 52.3 -14.4 100 11000 130 -2.000 VVV ENRT XX MADE UP VORTAC\n12 52.3 -14.4 100 11000 130 0.000 VVV ENRT XX MADE UP VORTAC DME\n"
                              "3 52.35 -14.45 100 11100 130 0.000 TTT ENRT XX MADE UP TACAN\n"
                              "4 52.42 -14.2 200 10890 25 275.000 ILD XXDB XX 28L ILS-cat-I\n"  /* only the true course */
                              "6 52.42 -14.2 200 10890 10 300275.000 IGG XXDB XX 28R GS\n"       /* a glide slope without a localizer */
                              "15 52.42 -14.3 200 20000 25 300095.500 GXA XXDB XX 10 GLS\n";
    static const char cifp[] = "RWY:RW28L,     ,      ,00200, ,    , ,   ;N52251200,W014150000,0000;\nRWY:RW10R,     ,      ,00220, ,    , ,   ;N52252400,W014170000,0300;\n";
    char names[8][5];
    sbx_navxp_about a;
    const sbx_nav *n;
    const sbx_nav_pt *p;
    size_t issues;
    uint32_t i;
    T_CASE("navigation data: X-Plane 11, without a list of airports");
    T_EQ_INT(feed_xp(x, SBX_NAVXP_FIX, fix, sizeof fix - 1u, 50), 0);
    T_EQ_INT(feed_xp(x, SBX_NAVXP_NAV, nav, sizeof nav - 1u, 50), 0);
    T_EQ_INT(sbx_navxp_airport(x, "XXDB", slice_cstr(cifp)), 1);
    T_EQ_INT(sbx_navxp_near(x, "XXDB", 100, names, 8), 1);
    T_EQ_STR(names[0], "XXNB");
    sbx_navxp_get_about(x, &a);
    T_EQ_STR(a.source, "Navigraph (X-Plane 11)");
    T_EQ_INT(sbx_navxp_done(x), 0);
    T_EQ_INT(sbx_navxp_got(x)->left[SBX_NG_LINE], 1);
    n = cut(b, "XXDB", &issues);
    if (n != NULL) {
        T_EQ_INT(sbx_nav_find(n, "AFTER", (sbx_pt){52, -14}, NULL, 0), SBX_NAV_NONE); /* behind the 99 */
        p = sbx_nav_point(n, sbx_nav_find(n, "XXDB", (sbx_pt){52, -14}, NULL, 1u << SBX_NV_AIRPORT));
        T_ASSERT(p != NULL && fabs(p->pos.lat - 52.4216666) < 1e-4 && fabs(p->pos.lon + 14.266666) < 1e-4 && p->elev_ft == 210.0f); /* between its runway's ends */
        p = sbx_nav_point(n, sbx_nav_find(n, "VVV", (sbx_pt){52, -14}, NULL, 0));
        T_ASSERT(p != NULL && p->kind == SBX_NV_VOR && p->has_dme && p->khz == 110000 && strcmp(p->name, "MADE UP") == 0);
        p = sbx_nav_point(n, sbx_nav_find(n, "TTT", (sbx_pt){52, -14}, NULL, 0));
        T_ASSERT(p != NULL && p->kind == SBX_NV_DME && p->khz == 111000);
        p = sbx_nav_point(n, sbx_nav_find(n, "ILD", (sbx_pt){52, -14}, "XXDB", 1u << SBX_NV_LOC));
        T_ASSERT(p != NULL && fabs(sbx_angle((double)p->course + (double)p->var, 275.0)) < 0.01 && fabs((double)p->var) > 0.1 && !p->has_gs);
        p = sbx_nav_point(n, sbx_nav_find(n, "GXA", (sbx_pt){52, -14}, "XXDB", 1u << SBX_NV_GLS));
        T_ASSERT(p != NULL && fabsf(p->gs - 3.0f) < 0.001f && fabs(sbx_angle((double)p->course + (double)p->var, 95.5)) < 0.01);
        i = sbx_nav_find(n, "28L", (sbx_pt){52, -14}, "XXDB", 1u << SBX_NV_RUNWAY);
        p = sbx_nav_point(n, i);
        T_ASSERT(p != NULL && p->length_ft > 7000 && p->length_ft < 8000); /* with the 300 ft before the other threshold */
    }
    sbx_nav_drop(n);
    sbx_navxp_free(x);
    sbx_navb_free(b);
}

/* A runway that the data does not place: from the path to it, or from the caller. */
static void test_runway_places(void)
{
    static const char cifp[] = "RWY:RW28L,     ,      ,00200, ,    , ,   ;         ,          ,    ;\nRWY:RW10R,     ,      ,     , ,    , ,   ;         ,          ,    ;\n"
                               "RWY:RW16 ,     ,      ,00200, ,    , ,   ;         ,          ,    ;\nRWY:N    ,     ,      ,00200, ,    , ,   ;N52251200,W014150000,0000;\n"
                               "RWY:RW34 ,     ;\n";
    sbx_navb *b = sbx_navb_new();
    sbx_navxp *x = world_xp(b, 1u << 20, -1);
    const sbx_nav *n;
    const sbx_nav_pt *p;
    size_t issues;
    sbx_pt at = {52.51, -14.27}, far = {10, 10};
    T_CASE("navigation data: runways without coordinates");
    T_EQ_INT(sbx_navxp_runway(x, "XXDB", "10R", at, 300, 215), 0);
    T_EQ_INT(sbx_navxp_runway(x, "XXNB", "16", far, 0, 0), 0); /* another airport's */
    T_EQ_INT(sbx_navxp_runway(x, "XXDB", "GRASS", far, 0, 0), 0);
    T_EQ_INT(sbx_navxp_airport(x, "XXDB", slice_cstr(cifp)), 1);
    T_EQ_INT(sbx_navxp_got(x)->left[SBX_NG_PLACE], 0); /* 28L and 16 have a path to them */
    T_EQ_INT(sbx_navxp_got(x)->left[SBX_NG_NAME], 1);
    T_EQ_INT(sbx_navxp_got(x)->left[SBX_NG_LINE], 1);
    T_EQ_INT(sbx_navxp_done(x), 0);
    n = cut(b, "XXDB", &issues);
    if (n != NULL) {
        p = sbx_nav_point(n, sbx_nav_find(n, "10R", at, "XXDB", 1u << SBX_NV_RUNWAY));
        T_ASSERT(p != NULL && fabs(p->pos.lat - at.lat) < 1e-6 && fabs(p->pos.lon - at.lon) < 1e-6 && p->elev_ft == 215.0f);
        p = sbx_nav_point(n, sbx_nav_find(n, "28L", at, "XXDB", 1u << SBX_NV_RUNWAY));
        T_ASSERT(p != NULL && fabs(p->pos.lat - 52.49898) < 1e-5 && p->tch_ft == 52.0f);
    }
    sbx_nav_drop(n);
    sbx_navxp_free(x);
    sbx_navb_free(b);
}

/* ---- what is wrong -------------------------------------------------------------------------- */

static int first_lines(const char *z)
{
    sbx_navb *b = sbx_navb_new();
    sbx_navxp *x = sbx_navxp_new(b);
    int r = feed_xp(x, SBX_NAVXP_FIX, z, strlen(z), 3);
    sbx_navxp_free(x);
    sbx_navb_free(b);
    return r;
}

/* The one line of a file, and why it is left out. */
static void left_out(int file, const char *line, int why)
{
    char z[400];
    sbx_navb *b = sbx_navb_new();
    sbx_navxp *x = sbx_navxp_new(b);
    const sbx_nav_got *g;
    int i;
    snprintf(z, sizeof z, "I\n1200 Version - data cycle 2601\n\n%s\n99\n", line);
    T_EQ_INT(feed_xp(x, file, z, strlen(z), 1000), 0);
    g = sbx_navxp_got(x);
    for (i = 0; i < SBX_NG_COUNT; i++)
        if (g->left[i] != (i == why ? 1u : 0u))
            t_fail(__FILE__, __LINE__, "\"%s\": %d lines left out for %d", line, (int)g->left[i], i);
    T_EQ_INT(g->points + g->airways + g->holds + g->squares, 0);
    sbx_navxp_free(x);
    sbx_navb_free(b);
}

static void test_wrong_lines(void)
{
    T_CASE("navigation data: files that are none, and lines that are left out");
    T_EQ_INT(first_lines("I\n1200 Version - data cycle 2601\n99\n"), 0);
    T_EQ_INT(first_lines("A\r\n1101 Version - data cycle 2601\r\n"), 0);
    T_EQ_INT(first_lines("\xef\xbb\xbfI\n1101 Version - data\n"), 0);
    T_EQ_INT(first_lines("I\n600 Version - data cycle 2601\n"), SBX_NAVXP_OLD);
    T_EQ_INT(first_lines("I\n810 Version\n"), SBX_NAVXP_OLD);
    T_EQ_INT(first_lines("I\nVersion 1200\n"), SBX_NAVXP_OTHER);
    T_EQ_INT(first_lines("Hello\n1200 Version\n"), SBX_NAVXP_OTHER);
    T_EQ_INT(first_lines("I\n"), SBX_NAVXP_OTHER);
    T_EQ_INT(first_lines(""), SBX_NAVXP_OTHER);
    left_out(SBX_NAVXP_FIX, "52.1 -14.0 AAAAA ENRT", SBX_NG_LINE);
    left_out(SBX_NAVXP_FIX, "93.1 -14.0 AAAAA ENRT XX 1", SBX_NG_PLACE);
    left_out(SBX_NAVXP_FIX, "nan -14.0 AAAAA ENRT XX 1", SBX_NG_PLACE);
    left_out(SBX_NAVXP_FIX, "52.1 inf AAAAA ENRT XX 1", SBX_NG_PLACE);
    left_out(SBX_NAVXP_FIX, "52.1 -14.0 TOOLONG ENRT XX 1", SBX_NG_NAME);
    left_out(SBX_NAVXP_FIX, "52.1 -14.0 A_B ENRT XX 1", SBX_NG_NAME);
    left_out(SBX_NAVXP_FIX, "52.1 -14.0 AAAAA TOOLONG XX 1", SBX_NG_NAME);
    left_out(SBX_NAVXP_FIX, "52.1 -14.0 AAAAA ENRT XXX 1", SBX_NG_NAME);
    left_out(SBX_NAVXP_NAV, "3 52.1 -14.0 0 11000 130 0.0 AAA ENRT", SBX_NG_LINE);
    left_out(SBX_NAVXP_NAV, "x 52.1 -14.0 0 11000 130 0.0 AAA ENRT XX NAME", SBX_NG_LINE);
    left_out(SBX_NAVXP_NAV, "42 52.1 -14.0 0 11000 130 0.0 AAA ENRT XX NAME", SBX_NG_CODE);
    left_out(SBX_NAVXP_NAV, "3 52.1 -14.0 0 11O00 130 0.0 AAA ENRT XX NAME", SBX_NG_NUMBER);
    left_out(SBX_NAVXP_NAV, "4 52.1 -14.0 0 11000 130 0.0 AAA XXDB XX GRASS ILS-cat-I", SBX_NG_NAME);
    left_out(SBX_NAVXP_AWY, "AAAAA XX 11 BBBBB XX 11 N 1 50 100", SBX_NG_LINE);
    left_out(SBX_NAVXP_AWY, "AAAAA XX 12 BBBBB XX 11 N 1 50 100 Q1", SBX_NG_CODE);
    left_out(SBX_NAVXP_AWY, "AAAAA XX 11 BBBBB XX 11 Z 1 50 100 Q1", SBX_NG_CODE);
    left_out(SBX_NAVXP_AWY, "AAAAA XX 11 BBBBB XX 11 N 1 -50 100 Q1", SBX_NG_NUMBER);
    left_out(SBX_NAVXP_AWY, "AAAAA XX 11 BB*BB XX 11 N 1 50 100 Q1", SBX_NG_NAME);
    left_out(SBX_NAVXP_AWY, "AAAAA XX 11 BBBBB XX 11 N 1 50 100 TOOLONGQ1", SBX_NG_NAME);
    left_out(SBX_NAVXP_HOLD, "AAAAA XX ENRT 11 90.0 1.0 0.0 R 0 0", SBX_NG_LINE);
    left_out(SBX_NAVXP_HOLD, "AAAAA XX ENRT 11 90.0 1.0 0.0 E 0 0 0", SBX_NG_CODE);
    left_out(SBX_NAVXP_HOLD, "AAAAA XX ENRT 11 90.0 1.0 4.0 R 0 0 0", SBX_NG_NUMBER);
    left_out(SBX_NAVXP_HOLD, "AAAAA XX ENRT 11 90.0 0.0 0.0 R 0 0 0", SBX_NG_NUMBER);
    left_out(SBX_NAVXP_HOLD, "AAAAA XX ENRT 11 400.0 1.0 0.0 R 0 0 0", SBX_NG_NUMBER);
    left_out(SBX_NAVXP_MORA, "+99 +000 001 002", SBX_NG_LINE);
    left_out(SBX_NAVXP_MORA, "+50 +000 0X1", SBX_NG_NUMBER);
    left_out(SBX_NAVXP_APTMETA, "XXDB XX 52.4 -6.2 242 C 8500 I 5000", SBX_NG_LINE);
    left_out(SBX_NAVXP_APTMETA, "XXDBX XX 52.4 -6.2 242 C 8500 I 5000 -1", SBX_NG_NAME);
    left_out(SBX_NAVXP_APTMETA, "XXDB XX 52.4 -196.2 242 C 8500 I 5000 -1", SBX_NG_PLACE);
    left_out(SBX_NAVXP_APTMETA, "XXDB XX 52.4 -6.2 high C 8500 I 5000 -1", SBX_NG_NUMBER);
}

/* One airspace of class C with that in it: how many are read, and how many are left out. */
static void airspace(const char *z, size_t read, size_t left)
{
    char t[2000];
    sbx_navb *b = sbx_navb_new();
    sbx_navxp *x = sbx_navxp_new(b);
    const sbx_nav_got *g;
    snprintf(t, sizeof t, "AC C\nAN MADE UP\n%s\n", z);
    T_EQ_INT(feed_xp(x, SBX_NAVXP_AIRSPACE, t, strlen(t), 7), 0);
    g = sbx_navxp_got(x);
    if (g->spaces != read || g->left[SBX_NG_LINE] != left)
        t_fail(__FILE__, __LINE__, "\"%s\": %d airspaces, %d left out", z, (int)g->spaces, (int)g->left[SBX_NG_LINE]);
    sbx_navxp_free(x);
    sbx_navb_free(b);
}

static void test_airspaces(void)
{
#define FLOOR "AL GND\nAH 2500 MSL\n"
#define MID "V X=52:30:00 N 014:15:00 W\n"
    static const char *const good[] = {
        FLOOR MID "DC 5", FLOOR MID "DC 5.25", FLOOR "v x=52.5 n 14.25w\ndc 5", FLOOR "V X=52:30.0 N 014:15.0 W\nV D=-\nDA 5,90,80",
        FLOOR MID "V W=1,2\nSP 0,1\nSB 1,2\nAT 52:30:00 N 014:15:00 W\n* DC -1\nDC 5",       /* how it is drawn, and a comment */
        "AL 1500 AGL\nAH FL 95\n" MID "DC 5", "AL FL95\nAH UNL\n" MID "DC 5", "AL 2000ft MSL\nAH 9500 ft\n" MID "DC 5", "AL SFC\nAH 1000 SFC\n" MID "DC 5",
        FLOOR "DP 52:30:00 N 014:15:00 W\nDP 52:40:00 N 014:15:00 W\nDP 52:40:00 N 014:30:00 W",
        FLOOR "DP 52:30:00 N 179:50:00 E\nDP 52:40:00 N 179:50:00 E\nDP 52:40:00 N 179:50:00 W",
    };
    static const char *const wrong[] = {
        "", FLOOR, "AL GND\n" MID "DC 5", "AH FL 95\n" MID "DC 5",                             /* something is missing */
        "AL HIGH\nAH FL 95\n" MID "DC 5", "AL GND\nAH FL 9999\n" MID "DC 5", "AL -500 MSL\nAH FL95\n" MID "DC 5", "AL FL 45 AGL\nAH FL95\n" MID "DC 5",
        "AL GND\nAH 2500 FEET\n" MID "DC 5",
        FLOOR "DC 5", FLOOR MID "DC", FLOOR MID "DC 0", FLOOR MID "DC -5", FLOOR MID "DC 1000", FLOOR MID "DC nan", FLOOR MID "DC 1e9",
        FLOOR MID "DA 5,90", FLOOR MID "DA 5,90,361", FLOOR MID "V D=x\nDA 5,90,180", FLOOR "V X=95:00:00 N 014:15:00 W\nDC 5", FLOOR "V X=52:61:00 N 014:15:00 W\nDC 5",
        FLOOR "V X=52:30:00:00 N 014:15:00 W\nDC 5", FLOOR "V X=52:30:00 014:15:00\nDC 5", FLOOR "V X 52:30:00 N 014:15:00 W\nDC 5",
        FLOOR MID "DB 52:40:00 N 014:15:00 W", FLOOR MID "DB 52:40:00 N 014:15:00 W,12:40:00 S 014:15:00 E",
        FLOOR "DP 52:30:00 N 014:15:00 W\nDP 52:40:00 N 014:15:00 W",
    };
    char *z, big[1200];
    size_t i, n = 0;
    T_CASE("navigation data: airspaces");
    for (i = 0; i < N(good); i++)
        airspace(good[i], 1, 0);
    for (i = 0; i < N(wrong); i++)
        airspace(wrong[i], 0, 1);
    n = (size_t)snprintf(big, sizeof big, FLOOR MID "DC 5\nAN ");
    memset(big + n, 'x', 1000);
    big[n + 1000] = '\0';
    airspace(big, 1, 0);
    /* more corners than any has: that one is left out, the next one is read */
    z = malloc(60u * 21000u + 200u);
    n = (size_t)snprintf(z, 200, "AC C\n" FLOOR);
    for (i = 0; i < 21000; i++)
        n += (size_t)snprintf(z + n, 60, "DP 52:%02d:%02d.%d N 014:%02d:00 W\n", (int)(i / 600 % 60), (int)(i / 10 % 60), (int)(i % 10), i < 10500 ? 15 : 45);
    n += (size_t)snprintf(z + n, 150, "AC D\n" FLOOR MID "DC 5\nAC UNCLASSIFIED\nDC 5\nAC Q\n");
    {
        sbx_navb *b = sbx_navb_new();
        sbx_navxp *x = sbx_navxp_new(b);
        T_EQ_INT(feed_xp(x, SBX_NAVXP_AIRSPACE, z, n, 5000), 0);
        T_EQ_INT(sbx_navxp_got(x)->spaces, 1);
        T_EQ_INT(sbx_navxp_got(x)->left[SBX_NG_LINE], 1);
        sbx_navxp_free(x);
        sbx_navb_free(b);
    }
    free(z);
#undef FLOOR
#undef MID
}

/* Routes with a leg that is none are left out whole, and the others stay. */
static void test_wrong_legs(void)
{
    static const char *const good = "STAR:%03d,2,%s ,ALL  ,QUMIX,XX,E,A,E   , ,   ,%s, ,    ,  , , ,      ,    ,    ,%s,%s,%c,%s,     ,     , ,%s,    ,   ,     ,  , , , , , , ;\n";
    static const struct {
        const char *path, *crs, *dist, *alt, *spd;
        char code;
        int why, routes;
    } t[] = {{"TF", "    ", "    ", "05000", "   ", '+', -1, 1},           {"ZZ", "    ", "    ", "05000", "   ", '+', SBX_NG_CODE, 0},
             {"  ", "    ", "    ", "05000", "   ", '+', SBX_NG_CODE, 0}, {"TF", "9999", "    ", "05000", "   ", '+', SBX_NG_NUMBER, 1},
             {"TF", "    ", "T0X0", "05000", "   ", '+', SBX_NG_NUMBER, 1}, {"TF", "    ", "    ", "5K   ", "   ", '+', SBX_NG_NUMBER, 1},
             {"TF", "    ", "    ", "05000", "FST", '+', SBX_NG_NUMBER, 1}, {"TF", "    ", "    ", "05000", "   ", 'Q', SBX_NG_CODE, 1}};
    size_t i;
    T_CASE("navigation data: legs that are wrong");
    for (i = 0; i < N(t); i++) {
        char z[1000];
        sbx_navb *b = sbx_navb_new();
        sbx_navxp *x = world_xp(b, 1u << 20, -1);
        const sbx_nav *n;
        const sbx_nav_route *r;
        const sbx_nav_got *g;
        size_t k, m, issues, len;
        len = (size_t)snprintf(z, sizeof z, good, 10, "WRONG", "IF", "    ", "    ", ' ', "     ", "   ");
        len += (size_t)snprintf(z + len, sizeof z - len, good, 20, "WRONG", t[i].path, t[i].crs, t[i].dist, t[i].code, t[i].alt, t[i].spd);
        T_EQ_INT(sbx_navxp_airport(x, "XXDB", slice_make(z, len)), 1);
        T_EQ_INT(sbx_navxp_done(x), 0);
        g = sbx_navxp_got(x);
        for (k = 0; k < SBX_NG_COUNT; k++)
            T_EQ_INT(g->left[k], (int)k == t[i].why || (k == SBX_NG_LEG && t[i].routes == 0) ? 1 : 0);
        n = cut(b, "XXDB", &issues);
        m = n != NULL ? sbx_nav_routes(n, "XXDB", &r) : 99;
        T_EQ_INT(m, t[i].routes);
        sbx_nav_drop(n);
        sbx_navxp_free(x);
        sbx_navb_free(b);
    }
}

/* Every file cut off anywhere, and with any byte of it changed: no crash (the sanitizers look on), and
 * whatever comes out is a set that can be written and read. */
static void test_torn(void)
{
    static const char *const files[] = {"xplane/earth_nav.dat", "xplane/earth_awy.dat", "xplane/earth_hold.dat", "xplane/earth_aptmeta.dat", "xplane/airspaces/airspace.txt"};
    static const int which[] = {SBX_NAVXP_NAV, SBX_NAVXP_AWY, SBX_NAVXP_HOLD, SBX_NAVXP_APTMETA, SBX_NAVXP_AIRSPACE};
    size_t f, i, n, seed = 1;
    T_CASE("navigation data: torn files");
    for (f = 0; f < N(files) + 2u; f++) {
        char *p = slurp(f < N(files) ? files[f] : f == N(files) ? "xplane/CIFP/XXDB.dat" : "arinc424.txt", &n);
        for (i = 0; i < 60; i++) {
            sbx_navb *b = sbx_navb_new();
            sbx_navxp *x = NULL;
            char *q = malloc(n + 1u);
            size_t m = i < 30 ? n * i / 30u : n, k;
            memcpy(q, p, n);
            for (k = 0; i >= 30 && k < 40; k++) {
                seed = seed * 1103515245u + 12345u;
                q[(seed >> 8) % n] = " ,;-0919TFLRXZ\n\0\xff"[(seed >> 3) % 17u];
            }
            if (f <= N(files)) {
                x = world_xp(b, 1u << 20, f < N(files) ? which[f] : -1);
                if (f < N(files))
                    (void)feed_xp(x, which[f], q, m, 1000);
                T_ASSERT(sbx_navxp_airport(x, "XXDB", f == N(files) ? slice_make(q, m) : slice_cstr("")) >= 0);
                T_EQ_INT(sbx_navxp_done(x), 0);
            } else {
                sbx_nav424 *a = sbx_nav424_new(b);
                T_EQ_INT(sbx_nav424_feed(a, q, m), 0);
                T_ASSERT(sbx_nav424_end(a) >= 0);
                sbx_nav424_free(a);
            }
            {
                const sbx_nav *s = NULL, *again = NULL;
                sbx_navb_cut c;
                char err[400];
                buf o;
                memset(&c, 0, sizeof c);
                c.icao = "XXDB";
                buf_init(&o, SBX_NAV_FILE_MAX);
                if (sbx_navb_make(b, &c, &s, NULL, TEXT_ENGLISH, err, sizeof err) == 0) {
                    T_EQ_INT(sbx_nav_write(s, &o), 0);
                    T_EQ_INT(sbx_nav_read(buf_slice(&o), &again, TEXT_ENGLISH, err, sizeof err), 0);
                }
                sbx_nav_drop(s);
                sbx_nav_drop(again);
                buf_free(&o);
            }
            sbx_navxp_free(x);
            sbx_navb_free(b);
            free(q);
        }
        free(p);
    }
}

static void test_not_records(void)
{
    sbx_navb *b = sbx_navb_new();
    sbx_nav424 *x = sbx_nav424_new(b);
    char z[3000];
    T_CASE("navigation data: no ARINC 424 records at all");
    T_EQ_INT(sbx_nav424_feed(x, "Hello\nSome text\n", 16), 0);
    T_EQ_INT(sbx_nav424_end(x), 1);
    memset(z, 'S', sizeof z);
    T_EQ_INT(sbx_nav424_feed(x, z, sizeof z), 0); /* one line without an end */
    T_EQ_INT(sbx_nav424_end(x), 1);
    T_EQ_STR(sbx_nav424_cycle(x), "");
    sbx_nav424_free(x);
    sbx_navb_free(b);
}

static void test_info(void)
{
    static const struct {
        const char *z, *cycle;
    } t[] = {{"AIRAC cycle    : 2601\nVersion        : 1\n", "2601"}, {"{\"cycle\":\"2602\",\"revision\":\"1\"}", "2602"}, {"cycle: 9999\n", ""}, {"", ""}, {"cycle", ""}, {"cycle 26", ""}};
    size_t i;
    T_CASE("navigation data: cycle_info.txt and cycle.json");
    for (i = 0; i < N(t); i++) {
        sbx_navb *b = sbx_navb_new();
        sbx_navxp *x = sbx_navxp_new(b);
        sbx_navxp_about a;
        sbx_navxp_info(x, slice_cstr(t[i].z));
        sbx_navxp_get_about(x, &a);
        T_EQ_STR(a.cycle, t[i].cycle);
        sbx_navxp_free(x);
        sbx_navb_free(b);
    }
}

/* Whose data it is, from what the files say themselves. What may be shared hangs on this. */
static void test_providers(void)
{
    static const struct {
        const char *line, *source;
    } arinc[] = {
        {"HDR01SOMEBODY    001P000000000     2601  01-JAN-202600:00:00  INVENTED", "ARINC 424"},
        {"HDR01JEPPESEN    001P000000000     2601", "Jeppesen (ARINC 424)"},
        {"HDR02 made with jeppesen data", "Jeppesen (ARINC 424)"},
        {"Copyright (c) 2026 Jeppesen", "Jeppesen (ARINC 424)"},
        {"HDR01NaviGraph, Datasource Jeppesen", "Navigraph (ARINC 424)"},
        {"HDR04 LUFTHANSA SYSTEMS", "Lufthansa Systems (ARINC 424)"},
        {"HDR01LIDO/FMS", "Lido (ARINC 424)"},
        {"HDR01 CONSOLIDATED SOLIDO VALIDO", "ARINC 424"},
        {"HDR05Honeywell International", "Honeywell (ARINC 424)"},
    };
    static const char *const xp[] = {"NAVIGRAPH", "Copyright (c) 2026 Jeppesen", "Navigraph", "somebody", ""};
    static const char *const named[] = {"Navigraph (X-Plane 12)", "Jeppesen (X-Plane 12)", "Navigraph (X-Plane 12)", "X-Plane 12", "X-Plane 12"};
    size_t i, len;
    char *p = slurp("arinc424.txt", &len), line[400], source[48];
    T_CASE("navigation data: whom the files name");
    for (i = 0; i < N(arinc); i++) {
        sbx_navb *b = sbx_navb_new();
        sbx_nav424 *x = sbx_nav424_new(b);
        snprintf(line, sizeof line, "%s\n", arinc[i].line);
        T_EQ_INT(sbx_nav424_feed(x, line, strlen(line)), 0);
        T_EQ_INT(sbx_nav424_feed(x, p + 134, len - 134), 0);
        T_EQ_INT(sbx_nav424_end(x), 0);
        sbx_nav424_source(x, source);
        T_EQ_STR(source, arinc[i].source);
        T_EQ_INT(sbx_nav_may_share(source), strcmp(source, "ARINC 424") == 0);
        sbx_nav424_free(x);
        sbx_navb_free(b);
    }
    for (i = 0; i < N(xp); i++) {
        sbx_navb *b = sbx_navb_new();
        sbx_navxp *x = sbx_navxp_new(b);
        sbx_navxp_about a;
        snprintf(line, sizeof line, "I\n1200 Version - data cycle 2601, build 1, metadata X. %s\n\n 52.1 -14.0 AAAAA ENRT XX 1\n99\n", xp[i]);
        (void)feed_xp(x, SBX_NAVXP_FIX, line, strlen(line), 50);
        sbx_navxp_get_about(x, &a);
        T_EQ_STR(a.source, named[i]);
        T_ASSERT(!sbx_nav_may_share(a.source)); /* X-Plane's never, whatever they say */
        sbx_navxp_free(x);
        sbx_navb_free(b);
    }
    T_ASSERT(!sbx_nav_may_share("") && !sbx_nav_may_share("arinc 424") && !sbx_nav_may_share("ARINC 424 "));
    free(p);
}

void suite_sbx_navimport(void)
{
    test_providers();
    test_numbers();
    test_places();
    test_cycles();
    test_lines();
    test_xplane();
    test_arinc();
    test_xplane_11();
    test_runway_places();
    test_wrong_lines();
    test_airspaces();
    test_wrong_legs();
    test_torn();
    test_not_records();
    test_info();
}

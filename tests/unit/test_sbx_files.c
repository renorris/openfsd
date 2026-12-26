/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Airport and scenario files of the sweatbox: .apt and .air (src/sweatbox/),
 * the geography under them, and what the checks find.
 *
 * OPENFSD_SWEATBOX_CORPUS=DIR also reads every .apt and .air below DIR. */
#include <dirent.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "sbx_text.h"
#include "suites.h"

#include "core/buf.h"
#include "core/slice.h"
#include "sweatbox/air.h"
#include "sweatbox/apt.h"
#include "sweatbox/aptdat.h"
#include "sweatbox/native.h"
#include "text/sweatbox.h"

#define DIR_FIX "tests/fixtures/sweatbox/"

static int near(double a, double b, double by) { return fabs(a - b) <= by; }

static char *slurp(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    char *b = malloc(SBX_FILE_MAX + 2u);
    *n = 0;
    if (f != NULL && b != NULL)
        *n = fread(b, 1, SBX_FILE_MAX + 1u, f);
    if (f == NULL)
        t_fail(__FILE__, __LINE__, "cannot open %s", path);
    else
        fclose(f);
    return b;
}

static int read_apt(const char *text, sbx_apt *a, sbx_issues *is)
{
    if (is != NULL)
        sbx_issues_init(is);
    return sbx_apt_read(slice_cstr(text), a, is);
}

static int read_air(const char *text, sbx_air *a, sbx_issues *is)
{
    if (is != NULL)
        sbx_issues_init(is);
    return sbx_air_read(slice_cstr(text), a, is);
}

/* An airport from a fixture. */
static void load(const char *name, sbx_apt *a)
{
    char path[128];
    size_t n;
    char *b;
    snprintf(path, sizeof path, DIR_FIX "%s", name);
    b = slurp(path, &n);
    T_EQ_INT(sbx_apt_read(slice_make(b, n), a, NULL), 0);
    free(b);
}

static const sbx_issue *find_code(const sbx_issues *is, int code)
{
    size_t i;
    for (i = 0; i < is->n; i++)
        if (is->v[i].code == code)
            return &is->v[i];
    return NULL;
}

/* ---- what TWRTrainer takes: its own patterns, line by line ------------------ */

static int upper(char c) { return c >= 'A' && c <= 'Z'; }
static int digit(char c) { return c >= '0' && c <= '9'; }
static int word(char c) { return upper(c) || digit(c) || c == '_' || (c >= 'a' && c <= 'z'); }

/* -?\d+\.\d+ */
static const char *decimal(const char *p)
{
    const char *q;
    if (*p == '-')
        p++;
    for (q = p; digit(*p); p++)
        ;
    if (p == q || *p++ != '.')
        return NULL;
    for (q = p; digit(*p); p++)
        ;
    return p == q ? NULL : p;
}

static const char *runway_end(const char *p)
{
    if (*p < '1' || *p > '9')
        return NULL;
    if (digit(p[1])) {
        if (!(*p <= '2' || (*p == '3' && p[1] <= '6')))
            return NULL;
        p += 2;
    } else {
        p++;
    }
    return *p == 'L' || *p == 'R' || *p == 'C' ? p + 1 : p;
}

/* [A-Z]+\d* */
static const char *way_name(const char *p)
{
    const char *q = p;
    while (upper(*p))
        p++;
    if (p == q)
        return NULL;
    while (digit(*p))
        p++;
    return p;
}

static int whole_number(const char *p)
{
    const char *q;
    if (*p == '-')
        p++;
    for (q = p; digit(*p); p++)
        ;
    if (p == q)
        return 0;
    if (*p == '.')
        for (p++; digit(*p); p++)
            ;
    return *p == '\0';
}

static int airline_list(const char *p)
{
    int n;
    do {
        for (n = 0; word(*p); p++)
            n++;
        if (n < 2 || n > 3)
            return 0;
    } while (*p == ',' && *++p != '\0');
    return *p == '\0';
}

static int starts(const char *l, const char *key, const char **rest)
{
    size_t n = strlen(key);
    if (strncmp(l, key, n) != 0)
        return 0;
    *rest = l + n;
    return 1;
}

/* The first line of an .apt TWRTrainer would refuse, or 0. */
static int refused_apt(const buf *b)
{
    slice t = buf_slice(b), line;
    int no = 0, runway = 0, points = 0, section = 0; /* 1: takes one point, 2: many */
    while (t.n > 0) {
        char l[1024];
        const char *lf = memchr(t.p, '\n', t.n), *p;
        size_t n = lf ? (size_t)(lf - t.p) : t.n;
        no++;
        if (lf == NULL || n == 0 || t.p[n - 1u] != '\r' || n > sizeof l)
            return no;
        line = slice_make(t.p, n - 1u);
        t = slice_drop(t, n + 1u);
        memcpy(l, line.p, line.n);
        l[line.n] = '\0';
        if (l[0] == '\0' || l[0] == ';')
            continue;
        if (l[0] == '[') {
            if (section != 0 && points < section)
                return no;
            points = 0;
            runway = 0;
            section = 1;
            if (starts(l, "[PARKING ", &p)) {
                if (!word(*p))
                    return no;
                while (word(*p))
                    p++;
            } else if (starts(l, "[RUNWAY ", &p)) {
                p = runway_end(p);
                if (p == NULL || *p != '/' || (p = runway_end(p + 1)) == NULL)
                    return no;
                runway = 1;
                section = 2;
            } else if (starts(l, "[TAXIWAY ", &p)) {
                if ((p = way_name(p)) == NULL)
                    return no;
                section = 2;
            } else if (!starts(l, "[HOLD ", &p) || (p = way_name(p)) == NULL) {
                return no;
            }
            if (strcmp(p, "]") != 0)
                return no;
            continue;
        }
        if ((p = decimal(l)) != NULL) {
            if (*p != ' ' || (p = decimal(p + 1)) == NULL || *p != '\0' || section == 0 || (section == 1 && points > 0))
                return no;
            points++;
            continue;
        }
        if (runway && (strcmp(l, "turnoff=left") == 0 || strcmp(l, "turnoff=right") == 0))
            continue;
        if (runway && starts(l, "displaced threshold=", &p)) {
            size_t a = strspn(p, "0123456789"), c;
            if (a == 0 || p[a] != '/' || (c = strspn(p + a + 1, "0123456789")) == 0 || p[a + 1u + c] != '\0')
                return no;
            continue;
        }
        if (section != 0)
            return no;
        if (starts(l, "icao=", &p) ? strlen(p) == 4 :
            starts(l, "magnetic variation=", &p) || starts(l, "field elevation=", &p) || starts(l, "pattern elevation=", &p) ||
            starts(l, "pattern size=", &p) || starts(l, "initial climb props=", &p) || starts(l, "initial climb jets=", &p) ?
            whole_number(p) :
            starts(l, "jet airlines=", &p) || starts(l, "turboprop airlines=", &p) ? airline_list(p) :
            starts(l, "registration=", &p) && word(p[0]) && p[1] == '\0')
            continue;
        return no;
    }
    return section != 0 && points < section ? no : 0;
}

/* The same for an .air (callsigns and airports apart, which the caller looks at). */
static int refused_air(const buf *b)
{
    slice t = buf_slice(b);
    int no = 0;
    while (t.n > 0) {
        const char *lf = memchr(t.p, '\n', t.n), *p = t.p;
        size_t n = lf ? (size_t)(lf - t.p) : t.n, i, fields = 1;
        slice f[16];
        int v;
        no++;
        if (lf == NULL || n == 0 || p[n - 1u] != '\r')
            return no;
        t = slice_drop(t, n + 1u);
        n--;
        if (n == 0 || p[0] == ';')
            continue;
        f[0] = slice_make(p, 0);
        for (i = 0; i < n; i++) {
            if (p[i] == ':' && fields < 16u)
                f[fields++] = slice_make(p + i + 1u, 0);
            else
                f[fields - 1u].n++;
        }
        if (fields != 16 || f[2].n != 1 || memchr("PTJH", f[2].p[0], 4) == NULL || f[3].n != 1 ||
            memchr("VIDS", f[3].p[0], 4) == NULL || slice_to_int(f[6], 0, 100000, &v) != 0 || f[9].n != 4 ||
            slice_to_int(f[9], 0, 9999, &v) != 0 || f[10].n != 1 || memchr("NS", f[10].p[0], 2) == NULL ||
            slice_to_int(f[13], -2000, 100000, &v) != 0 || slice_to_int(f[14], 0, 2000, &v) != 0)
            return no;
        for (i = 0; i < f[15].n && digit(f[15].p[i]); i++)
            ;
        if (i == 0 || (i < f[15].n && (f[15].n < i + 4u || memcmp(f[15].p + i, " ; ", 3) != 0)))
            return no;
    }
    return 0;
}

/* ---- geography -------------------------------------------------------------- */

static void test_geo(void)
{
    sbx_pt a = {53.4213, -6.2701}, b, c;
    int d;
    T_CASE("geo");
    for (d = 0; d < 360; d += 15) {
        b = sbx_offset(a, d, 12.5);
        T_ASSERT(near(sbx_dist_nm(a, b), 12.5, 1e-9));
        T_ASSERT(fabs(sbx_angle(d, sbx_bearing(a, b))) < 1e-9);
    }
    b.lat = 54.4213;
    b.lon = -6.2701;
    T_ASSERT(near(sbx_dist_nm(a, b), 60.04, 0.01));
    T_ASSERT(near(sbx_bearing(a, b), 0, 1e-9));
    T_ASSERT(near(sbx_norm360(-10), 350, 1e-12) && sbx_norm360(360) == 0);
    T_ASSERT(sbx_angle(350, 10) == 20 && sbx_angle(10, 350) == -20);
    /* over the 180th meridian */
    a.lat = b.lat = -17.7;
    a.lon = 179.9;
    b.lon = -179.9;
    T_ASSERT(near(sbx_dist_nm(a, b), 11.44, 0.02));
    T_ASSERT(near(sbx_bearing(a, b), 90, 0.1));
    c = sbx_offset(a, 90, sbx_dist_nm(a, b));
    T_ASSERT(near(c.lon, -179.9, 1e-5));
}

static void test_magvar(void)
{
    size_t n;
    char *text = slurp(DIR_FIX "wmm2025.tsv", &n), *p = text;
    int seen = 0;
    T_CASE("magnetic variation, NOAA's values");
    text[n] = '\0';
    while (*p) {
        double v[5];
        int k;
        char *lf = strchr(p, '\n');
        if (*p != '#') {
            for (k = 0; k < 5; k++) {
                size_t w = strcspn(p, "\t\n");
                T_EQ_INT(slice_to_double(slice_make(p, w), &v[k]), 0);
                p += w + (p[w] == '\t');
            }
            /* feet above sea level for km above the ellipsoid: the same thing to this function */
            T_ASSERT(fabs(sbx_angle(-v[4], sbx_magvar_west(v[2], v[3], v[1] / 0.0003048, v[0]))) <= 0.0051);
            seen++;
        }
        p = lf ? lf + 1 : p + strlen(p);
    }
    T_EQ_INT(seen, 100);
    T_ASSERT(near(sbx_magvar_west(53.4213, -6.2701, 242, 2025), 1.5, 0.1));
    /* the poles, and nonsense, give a number */
    T_ASSERT(isfinite(sbx_magvar_west(90, 0, 0, 2025)) && isfinite(sbx_magvar_west(-90, 180, 0, 1900)));
    free(text);
}

/* ---- .apt --------------------------------------------------------------------- */

static void test_apt_read(void)
{
    sbx_apt a;
    sbx_issues is;
    sbx_runway r;
    sbx_pt mid;
    size_t n;
    int end, i;
    char *b = slurp(DIR_FIX "EIDW.apt", &n);
    T_CASE("read an .apt");
    sbx_issues_init(&is);
    T_EQ_INT(sbx_apt_read(slice_make(b, n), &a, &is), 0);
    T_EQ_INT(is.n, 0);
    T_EQ_STR(a.icao, "EIDW");
    T_ASSERT(a.magvar == 1.5 && a.field_ft == 242 && a.pattern_ft == 1200 && a.pattern_nm == 1);
    T_ASSERT(a.climb_props_ft == 3000 && a.climb_jets_ft == 4000);
    T_EQ_STR(a.jets, "EIN,RYR,BAW,DLH,FDX");
    T_EQ_STR(a.turboprops, "EAI,EUK");
    T_EQ_STR(a.registration, "E");
    T_ASSERT(a.lead != NULL && strstr(a.lead, "like Dublin") != NULL);
    i = sbx_apt_find(&a, SBX_RUNWAY, "28l", &end);
    T_ASSERT(i >= 0 && end == 1);
    if (i >= 0) {
        T_ASSERT(a.s[i].have_displaced && a.s[i].displaced_ft[0] == 0 && a.s[i].displaced_ft[1] == 330);
        T_EQ_INT(a.s[i].turnoff, SBX_TURNOFF_LEFT);
    }
    T_EQ_INT(sbx_apt_runway(&a, "28L", &r), 0);
    T_ASSERT(near(r.course, 275.2, 0.3) && near(r.length_ft, 8800, 100));
    T_ASSERT(near(sbx_dist_ft(r.start, r.threshold), 330, 1));
    T_EQ_INT(sbx_apt_runway(&a, "10L", &r), 0);
    T_ASSERT(near(r.course, 95.2, 0.3) && r.end == 0);
    T_ASSERT(sbx_apt_runway(&a, "9", &r) == -1 && sbx_apt_find(&a, SBX_TAXIWAY, "ZZ", NULL) == -1);
    T_ASSERT(sbx_apt_find(&a, 0, "GA10", NULL) >= 0 && sbx_apt_find(&a, SBX_TAXIWAY, "GA10", NULL) == -1);
    T_EQ_INT(sbx_apt_centre(&a, &mid), 0);
    T_ASSERT(near(mid.lat, 53.427, 0.01) && near(mid.lon, -6.26, 0.01));
    sbx_apt_check(&a, &is);
    T_EQ_INT(is.n, 0);
    for (i = 0; (size_t)i < is.n; i++)
        printf("  %s\n", is.v[i].text);
    sbx_issues_free(&is);
    sbx_apt_free(&a);
    free(b);
}

static void test_apt_lenient(void)
{
    static const char text[] =
        "\xEF\xBB\xBF; Our field\r\n"
        ";\r\n"
        ";------\r\n"
        "ICAO = eidw ; not a chart\r\n"
        "\tMagnetic Variation=2.4W\r\n"
        "field elevation=242\r"
        "pattern elevation=1200\n"
        "registration=ei\n"
        "jet airlines=ein,ryr,\n"
        "runway=9\n"
        "\n"
        "; the long one\n"
        "[Runway 09/27]\n"
        "turnoff=LEFT\n"
        "displaced threshold=0/500\n"
        "53.4213 -6.29\n"
        "; in between\n"
        "53.4213\t-6.25\n"
        "[PARKING ga-1] ; grass\n"
        "53 -6.27\n"
        "53.1 -6.27\n"
        "[TAXIWAY A]\n"
        "53.4213 -6.2900\n"
        "53.4230 -6.2900\n"
        "[TAXIWAY A]\n"
        "53.4230 -6.2900\n"
        "53.4230 -6.2500\n"
        "53.4213 -6.2500\n"
        "[PARKING 1]\n"
        "53.42 -6.27\n"
        "[PARKING 1]\n"
        "53.42 -6.28\n"
        "[TAXIWAY B]\n"
        "53.42 -6.27\n"
        "[GATE 7]\n"
        "53.42 -6.27\n"
        "no idea what this is\n"
        "[HOLD H1]\n"
        "53.4230 -6.27\n"
        "; the end";
    sbx_apt a, again;
    sbx_issues is;
    buf out;
    int i;
    T_CASE("read a messy .apt");
    T_EQ_INT(read_apt(text, &a, &is), 0);
    T_EQ_STR(a.icao, "EIDW");
    T_ASSERT(a.magvar == 2.4 && a.field_ft == 242 && a.pattern_ft == 1200);
    T_EQ_STR(a.registration, "EI");
    T_EQ_STR(a.jets, "EIN,RYR");
    T_EQ_STR(a.turboprops, "EGF,USA,COA,CJC,JZA"); /* TWRTrainer's own */
    i = sbx_apt_find(&a, SBX_RUNWAY, "9", NULL);
    T_ASSERT(i >= 0 && a.s[i].npt == 2 && a.s[i].turnoff == SBX_TURNOFF_LEFT && a.s[i].displaced_ft[1] == 500);
    if (i >= 0)
        T_EQ_STR(a.s[i].lead, "runway=9\n\nthe long one\nin between");
    i = sbx_apt_find(&a, SBX_TAXIWAY, "A", NULL);
    T_ASSERT(i >= 0 && sbx_apt_next_part(&a, i) == i + 1 && sbx_apt_next_part(&a, i + 1) == -1);
    T_ASSERT(sbx_apt_find(&a, SBX_HOLD, "H1", NULL) >= 0);
    T_EQ_INT(a.ns, 7); /* and not B, with one point */
    T_ASSERT(has_text(&is, T(sweatbox_apt_read_name_refused), "ga-1"));
    T_ASSERT(has_text(&is, T(sweatbox_apt_read_twice_renamed_parking), "1", "1_2"));
    T_ASSERT(has_text(&is, T(sweatbox_apt_read_taxiway_parts), "A"));
    T_ASSERT(has_text(&is, T(sweatbox_apt_read_no_section), "GATE"));
    T_ASSERT(has_text(&is, T(sweatbox_apt_read_unknown_line)));
    T_ASSERT(has_text(&is, T(sweatbox_apt_read_few_points_taxiway), "B"));
    T_ASSERT(has_text(&is, T(sweatbox_apt_read_one_point_parking), "ga-1"));
    T_EQ_INT(is.errors, 4);
    for (i = 0; (size_t)i < is.n; i++)
        if (text_like(is.v[i].text, T(sweatbox_apt_read_no_section)) != NULL)
            T_EQ_INT(is.v[i].line, 35);
    sbx_issues_free(&is);
    /* nothing of the text is lost, and writing settles */
    buf_init(&out, SBX_FILE_MAX);
    T_EQ_INT(sbx_apt_write(&a, &out, NULL), 0);
    T_EQ_INT(refused_apt(&out), 0);
    buf_putc(&out, '\0');
    {
        static const char *const kept[] = {"; Our field\r\n;\r\n;------\r\n; not a chart\r\n", "; the long one\r\n; in between",
            "; grass", "; 53.1 -6.27", "; runway=9\r\n", "; [GATE 7]\r\n; 53.42 -6.27\r\n; no idea what this is",
            "; the end"};
        size_t k;
        for (k = 0; k < sizeof kept / sizeof kept[0]; k++)
            if (out.p == NULL || strstr(out.p, kept[k]) == NULL)
                t_fail(__FILE__, __LINE__, "not in the file any more: %s", kept[k]);
    }
    T_EQ_INT(sbx_apt_read(slice_make(out.p, out.len - 1u), &again, NULL), 0);
    sbx_apt_free(&a);
    T_EQ_INT(sbx_apt_copy(&a, &again), 0);
    T_ASSERT(sbx_apt_equal(&a, &again));
    {
        buf two;
        buf_init(&two, SBX_FILE_MAX);
        T_EQ_INT(sbx_apt_write(&again, &two, NULL), 0);
        T_ASSERT(two.len == out.len - 1u && memcmp(two.p, out.p, two.len) == 0);
        buf_free(&two);
    }
    sbx_apt_free(&again);
    sbx_apt_free(&a);
    buf_free(&out);

    T_CASE("not an airport");
    T_ASSERT(read_apt("", &a, NULL) == -1 && a.ns == 0);
    T_ASSERT(read_apt("just text\nof some kind\n", &a, NULL) == -1);
    T_EQ_INT(sbx_apt_read(slice_make("icao=EIDW\n\0", 11), &a, NULL), -1);
    T_EQ_INT(read_apt("icao=EIDW", &a, NULL), 0);
    T_ASSERT(a.pattern_ft == 1000 && a.ns == 0);
    sbx_apt_free(&a);
    /* Latin-1 */
    T_EQ_INT(read_apt("; M\xFCnchen\nicao=EDDM\n", &a, NULL), 0);
    T_EQ_STR(a.lead, "M\xC3\xBCnchen");
    sbx_apt_free(&a);
}

/* What openfsd's format can hold and an .apt cannot. */
static void test_apt_export(void)
{
    sbx_apt a, b;
    sbx_issues lost;
    sbx_surface *s;
    buf out;
    int i;
    T_CASE("write an .apt from a richer airport");
    T_EQ_INT(read_apt("icao=EIDW\nmagnetic variation=2.4\nfield elevation=242\npattern elevation=1200\nregistration=E\n"
                      "[RUNWAY 9/27]\n53.4213 -6.2900\n53.4213 -6.2500\n"
                      "[TAXIWAY A]\n53.4200 -6.2700\n53.4230 -6.2700\n"
                      "[TAXIWAY A1]\n53.4230 -6.2700\n53.4230 -6.2600\n", &a, NULL), 0);
    s = sbx_apt_add(&a, SBX_TAXIWAY, "A", ""); /* a second part */
    T_ASSERT(s != NULL && sbx_surface_insert(s, 0, a.s[1].pt[1]) == 0 && sbx_surface_insert(s, 1, a.s[0].pt[0]) == 0);
    s = sbx_apt_add(&a, SBX_TAXIWAY, "1-B", "");
    T_ASSERT(s != NULL && sbx_surface_insert(s, 0, a.s[1].pt[1]) == 0 && sbx_surface_insert(s, 1, a.s[0].pt[1]) == 0);
    s = sbx_apt_add(&a, SBX_PARKING, "B-12", "");
    T_ASSERT(s != NULL && sbx_surface_insert(s, 0, a.s[1].pt[0]) == 0);
    if (s != NULL) {
        s->have_heading = 1;
        s->heading = 90;
    }
    memcpy(a.name, "Dublin", 7);
    memcpy(a.icao, "5TE", 4);
    a.jets[0] = '\0';
    a.freq[0].khz = 118600;
    a.nfreq = 1;
    buf_init(&out, SBX_FILE_MAX);
    sbx_issues_init(&lost);
    T_EQ_INT(sbx_apt_write(&a, &out, &lost), 0);
    T_EQ_INT(refused_apt(&out), 0);
    T_EQ_INT(sbx_apt_read(buf_slice(&out), &b, NULL), 0);
    T_EQ_INT(b.ns, a.ns);
    T_EQ_STR(b.icao, "X5TE");
    T_EQ_STR(b.s[1].name, "A");
    T_EQ_STR(b.s[2].name, "A1");
    T_EQ_STR(b.s[3].name, "A2"); /* A1 is a taxiway of its own */
    T_EQ_STR(b.s[4].name, "B1");
    T_EQ_STR(b.s[5].name, "B_12");
    T_ASSERT(b.s[0].npt == 3 && b.s[1].npt == 3); /* the crossing */
    T_ASSERT(has_text(&lost, T(sweatbox_apt_write_taxiway_part), "A", "A2"));
    T_ASSERT(has_text(&lost, T(sweatbox_apt_write_renamed_taxiway), "1-B", "B1"));
    T_ASSERT(has_text(&lost, T(sweatbox_apt_write_left_name)));
    T_ASSERT(has_text(&lost, TN(sweatbox_apt_write_left_parking, 1), 1));
    T_ASSERT(has_text(&lost, TN(sweatbox_apt_write_left_frequencies, 1), 1));
    T_ASSERT(has_text(&lost, T(sweatbox_apt_write_no_jets)) && has_like(&lost, TN(sweatbox_apt_write_points_added, 2)));
    T_EQ_INT(lost.errors, 0);
    sbx_issues_free(&lost);
    sbx_apt_free(&b);
    /* what cannot be written */
    i = sbx_apt_find(&a, SBX_TAXIWAY, "A1", NULL);
    sbx_surface_remove(&a.s[i], 0);
    out.len = 3;
    T_EQ_INT(sbx_apt_write(&a, &out, &lost), -1);
    T_ASSERT(out.len == 3 && lost.errors == 1 && lost.v[0].surface == i);
    sbx_issues_free(&lost);
    buf_free(&out);
    sbx_apt_free(&a);
}

/* ---- intersections ------------------------------------------------------------- */

static void test_join(void)
{
    sbx_apt a, b;
    sbx_join_at at[4];
    sbx_issues is;
    size_t n;
    int k;
    T_CASE("join");
    T_EQ_INT(read_apt("icao=EIDW\n"
                      "[RUNWAY 9/27]\n53.4200 -6.2900\n53.4200 -6.2500\n"
                      "[TAXIWAY A]\n53.4230 -6.2900\n53.4230 -6.2500\n"   /* parallel, far away */
                      "[TAXIWAY B]\n53.4240 -6.2800\n53.4190 -6.2800\n"   /* crosses both */
                      "[TAXIWAY C]\n53.4230 -6.2700\n53.42015 -6.2700\n"  /* ends 55 ft short of the runway */
                      "[TAXIWAY D]\n53.4230 -6.2600\n53.4205 -6.2600\n"   /* 180 ft short */
                      "[TAXIWAY E]\n53.4200 -6.2500\n53.4230 -6.2500\n",  /* end to end */
                      &a, NULL), 0);
    n = 12;
    T_EQ_INT(sbx_apt_join(&a, -1), 2 + 2 + 1 + 1 + 1);
    T_EQ_INT(sbx_apt_join(&a, -1), 0);
    T_EQ_INT(a.s[0].npt, 4); /* B, C */
    T_EQ_INT(a.s[1].npt, 5); /* B, C, D */
    T_EQ_INT(a.s[2].npt, 4);
    T_EQ_INT(a.s[3].npt, 2);
    T_EQ_INT(a.s[4].npt, 2);
    T_EQ_INT(a.s[5].npt, 2);
    T_ASSERT(near(a.s[0].pt[1].lon, -6.28, 1e-7) && near(a.s[0].pt[1].lat, 53.42, 1e-7));
    n = sbx_surface_joins(&a.s[0], &a.s[2], at, 4);
    T_ASSERT(n == 1 && at[0].ia == 1 && at[0].ib == 2 && at[0].ft < 1);
    T_EQ_INT(sbx_surface_joins(&a.s[0], &a.s[3], at, 4), 1);
    T_EQ_INT(sbx_surface_joins(&a.s[0], &a.s[4], at, 4), 0);
    T_EQ_INT(sbx_surface_joins(&a.s[0], &a.s[1], at, 4), 0);
    /* one surface only */
    T_EQ_INT(sbx_apt_copy(&b, &a), 0);
    sbx_surface_remove(&b.s[0], 1);
    sbx_surface_remove(&b.s[1], 1);
    T_EQ_INT(sbx_apt_join(&b, 1), 1);
    T_EQ_INT(sbx_apt_join(&b, 0), 1);
    T_ASSERT(sbx_apt_equal(&a, &b));
    sbx_apt_free(&b);
    sbx_apt_free(&a);

    T_CASE("lines that lie one on the other");
    for (k = 0; k < 2; k++) { /* the same points, whichever comes first */
        static const char *const line[2] = {"53.4200 -6.2700\n53.4160 -6.2600\n",
                                            "53.4200 -6.2700\n53.4180 -6.2650\n53.4170 -6.2625\n53.4150 -6.2575\n"};
        char text[256];
        snprintf(text, sizeof text, "icao=EIDW\n[TAXIWAY A]\n%s[TAXIWAY B]\n%s", line[k], line[!k]);
        T_EQ_INT(read_apt(text, &a, NULL), 0);
        T_EQ_INT(sbx_apt_join(&a, -1), 3);
        T_EQ_INT(a.s[k].npt, 4);
        T_EQ_INT(a.s[!k].npt, 5);
        T_ASSERT(near(a.s[k].pt[1].lat, 53.418, 1e-7) && near(a.s[k].pt[2].lat, 53.417, 1e-7));
        T_ASSERT(near(a.s[!k].pt[3].lat, 53.416, 1e-7));
        T_EQ_INT(sbx_apt_join(&a, -1), 0);
        sbx_apt_free(&a);
    }
    /* one that goes back and forth over itself does not grow */
    T_EQ_INT(read_apt("icao=EIDW\n[TAXIWAY A]\n53.418 -6.28\n53.418 -6.27\n53.418 -6.26\n"
                      "[TAXIWAY B]\n53.42 -6.27\n53.416 -6.26\n53.418 -6.265\n53.416 -6.26\n"
                      "[TAXIWAY C]\n53.42 -6.27\n53.416 -6.26\n", &a, NULL), 0);
    T_ASSERT(sbx_apt_join(&a, -1) > 0);
    T_EQ_INT(sbx_apt_join(&a, -1), 0);
    T_EQ_INT(a.s[1].npt, 5);
    T_EQ_INT(a.s[2].npt, 3);
    sbx_apt_free(&a);

    T_CASE("a runway's number of many digits");
    T_EQ_INT(read_apt("icao=EIDW\n[RUNWAY 99999999999999/27]\n53.4200 -6.2900\n53.4200 -6.2500\n", &a, NULL), 0);
    sbx_issues_init(&is);
    sbx_apt_check(&a, &is);
    T_ASSERT(is.n > 0);
    sbx_issues_free(&is);
    sbx_apt_free(&a);
}

/* So many stands of one long name: each has its own in the .apt, which has room for 15 letters. */
static void test_same_names(void)
{
    sbx_apt a, b;
    sbx_issues is;
    buf out;
    int i;
    T_CASE("1,500 stands of the same name");
    sbx_apt_init(&a);
    for (i = 0; i < 1500; i++) {
        sbx_surface *s = sbx_apt_add(&a, SBX_PARKING, "GENERALAVI9", "");
        sbx_pt p;
        p.lat = 53.4 + i * 1e-4;
        p.lon = -6.3;
        T_ASSERT(s != NULL && sbx_surface_insert(s, 0, p) == 0);
    }
    sbx_issues_init(&is);
    buf_init(&out, 4u << 20);
    T_EQ_INT(sbx_apt_write(&a, &out, &is), 0);
    T_EQ_INT(sbx_apt_read(buf_slice(&out), &b, NULL), 0);
    T_EQ_INT(b.ns, 1500);
    for (i = 0; i < (int)b.ns; i++) /* the name leads to this one, not to another */
        if (sbx_apt_find(&b, SBX_PARKING, b.s[i].name, NULL) != i)
            break;
    T_EQ_INT(i, 1500);
    buf_free(&out);
    sbx_issues_free(&is);
    sbx_apt_free(&a);
    sbx_apt_free(&b);
}

/* As large as an airport can be: a grid where everything crosses, and one
 * where everything lies in one place. Neither may take long. */
static void test_big(void)
{
    sbx_apt a;
    int i, k, added;
    sbx_issues is;
    buf out;
    T_CASE("large airports");
    sbx_apt_init(&a);
    for (i = 0; i < (int)SBX_APT_MAX_SURFACES; i++) {
        sbx_surface *s;
        char name[16];
        snprintf(name, sizeof name, "%c%d", 'A' + i % 26, i);
        s = sbx_apt_add(&a, SBX_TAXIWAY, name, "");
        T_ASSERT(s != NULL);
        if (s == NULL)
            break;
        for (k = 0; k < 4; k++) {
            sbx_pt p;
            double along = 0.001 * k, across = 0.0004 * (i % 1000);
            p.lat = 53.4 + (i % 2 ? along : across);
            p.lon = -6.3 + (i % 2 ? across : along);
            T_ASSERT(sbx_surface_insert(s, (size_t)k, p) == 0);
        }
    }
    T_ASSERT(sbx_apt_add(&a, SBX_TAXIWAY, "X", "") == NULL);
    added = sbx_apt_join(&a, -1);
    T_ASSERT(added > 0);
    sbx_issues_init(&is);
    sbx_apt_check(&a, &is);
    sbx_issues_free(&is);
    for (i = 0; i < (int)a.ns; i++)
        while (a.s[i].npt > 2)
            sbx_surface_remove(&a.s[i], 2);
    for (i = 0; i < (int)a.ns; i++) {
        a.s[i].pt[0].lat = 53.4 + 1e-6 * i;
        a.s[i].pt[1].lat = 53.401 - 1e-6 * i;
        a.s[i].pt[0].lon = -6.3;
        a.s[i].pt[1].lon = -6.299;
    }
    T_EQ_INT(sbx_apt_join(&a, -1), SBX_TOO_LARGE); /* each of them crosses all others */
    sbx_apt_check(&a, &is);
    T_ASSERT(find_code(&is, SBX_I_TOO_MUCH) != NULL);
    sbx_issues_free(&is);
    buf_init(&out, SBX_FILE_MAX);
    T_EQ_INT(sbx_apt_write(&a, &out, &is), -1);
    T_ASSERT(find_code(&is, SBX_I_TOO_MUCH) != NULL);
    sbx_issues_free(&is);
    buf_free(&out);
    sbx_apt_free(&a);
}

/* ---- checks ----------------------------------------------------------------------- */

static void want(const sbx_apt *a, int code, int severity, int surface, int point, int other)
{
    sbx_issues is;
    const sbx_issue *i;
    sbx_issues_init(&is);
    sbx_apt_check(a, &is);
    i = find_code(&is, code);
    t_checks++;
    if (i == NULL)
        t_fail(__FILE__, __LINE__, "%s: no issue with code %d", t_current, code);
    else if (i->severity != severity || i->surface != surface || i->point != point || i->other != other)
        t_fail(__FILE__, __LINE__, "%s: code %d has severity %d surface %d point %d other %d: %s", t_current, code,
               i->severity, i->surface, i->point, i->other, i->text);
    sbx_issues_free(&is);
}

#define FIELD "icao=EIDW\nmagnetic variation=2.4\nfield elevation=242\npattern elevation=1200\n"
#define RWY "[RUNWAY 9/27]\n53.4200 -6.2900\n53.4200 -6.2800\n53.4200 -6.2500\n"
#define TWY "[TAXIWAY A]\n53.4200 -6.2800\n53.4230 -6.2800\n"

static void check_file(const char *text, int code, int severity, int surface, int point, int other)
{
    sbx_apt a;
    T_CASE(text + sizeof FIELD - 1);
    T_EQ_INT(read_apt(text, &a, NULL), 0);
    want(&a, code, severity, surface, point, other);
    sbx_apt_free(&a);
}

static void test_apt_codes(void)
{
    sbx_apt a;
    sbx_issues is;
    T_CASE("nothing wrong");
    T_EQ_INT(read_apt(FIELD RWY TWY, &a, &is), 0);
    sbx_apt_check(&a, &is);
    T_EQ_INT(is.n, 0);
    sbx_issues_free(&is);

    T_CASE("codes");
    memcpy(a.icao, "E-DW", 5);
    want(&a, SBX_I_ICAO, SBX_WARN, -1, -1, -1);
    memcpy(a.icao, "EIDW", 5);
    a.magvar = -2.4;
    want(&a, SBX_I_VARIATION_SIGN, SBX_WARN, -1, -1, -1);
    a.magvar = 9;
    want(&a, SBX_I_VARIATION, SBX_WARN, -1, -1, -1);
    a.magvar = 2.4;
    a.pattern_ft = 242;
    want(&a, SBX_I_VALUE, SBX_WARN, -1, -1, -1);
    a.pattern_ft = 1200;
    memcpy(a.s[1].name, "A B", 4);
    want(&a, SBX_I_NAME_BAD, SBX_ERROR, 1, -1, -1);
    memcpy(a.s[1].name, "A", 2);
    sbx_surface_remove(&a.s[1], 1);
    want(&a, SBX_I_FEW_POINTS, SBX_ERROR, 1, -1, -1);
    sbx_apt_free(&a);
    T_EQ_INT(read_apt(FIELD RWY TWY "[HOLD H]\n53.4215 -6.28\n", &a, NULL), 0);
    memcpy(a.s[2].hold_runway, "36", 3);
    want(&a, SBX_I_HOLD_RUNWAY, SBX_WARN, 2, -1, -1);
    memcpy(a.s[2].name, "A", 2);
    want(&a, SBX_I_NAME_TWICE, SBX_WARN, 2, -1, 1);
    a.s[2].pt[0].lat = 53.425;
    want(&a, SBX_I_HOLD_ALONE, SBX_WARN, 2, 0, -1);
    a.s[2].kind = SBX_RUNWAY;
    memcpy(a.s[2].name, "27", 3);
    memcpy(a.s[2].name2, "9", 2);
    want(&a, SBX_I_NAME_TWICE, SBX_ERROR, 2, -1, 0);
    sbx_apt_free(&a);

    check_file(FIELD RWY TWY "[TAXIWAY C]\n53.4300 -6.2800\n53.4300 -6.2700\n", SBX_I_ALONE, SBX_WARN, 2, -1, -1);
    check_file(FIELD RWY TWY "[TAXIWAY C]\n53.4230 -6.2800\n53.4230 -6.2700\n53.4206 -6.2700\n", SBX_I_NEAR_MISS, SBX_WARN, 2,
               2, 0);
    check_file(FIELD RWY TWY "[TAXIWAY C]\n53.4230 -6.2700\n53.4190 -6.2700\n", SBX_I_CROSSING, SBX_WARN, 2, 0, 0);
    check_file(FIELD "[RUNWAY 12/30]\n53.4200 -6.2900\n53.4200 -6.2500\n", SBX_I_RUNWAY_NUMBER, SBX_WARN, 0, -1, -1);
    check_file(FIELD "[RUNWAY 9/28]\n53.4200 -6.2900\n53.4200 -6.2500\n", SBX_I_RUNWAY_ENDS, SBX_WARN, 0, -1, -1);
    check_file(FIELD "[RUNWAY 9/27]\ndisplaced threshold=5000/5000\n53.4200 -6.2900\n53.4200 -6.2500\n", SBX_I_DISPLACED,
               SBX_WARN, 0, -1, -1);
    check_file(FIELD RWY "[PARKING 1]\n53.4200 -6.7\n", SBX_I_FAR_AWAY, SBX_WARN, 1, 0, -1);
    check_file(FIELD TWY, SBX_I_NO_RUNWAY, SBX_WARN, -1, -1, -1);
    check_file(FIELD RWY "[TAXIWAY C]\n53.4200 -6.2800\n53.4240 -6.2800\n53.4220 -6.2800\n53.4260 -6.2800\n", SBX_I_ORDER,
               SBX_WARN, 1, 1, -1);
    check_file(FIELD "[RUNWAY 9/27]\n53.4200 -6.2900\n53.4210 -6.2700\n53.4200 -6.2500\n", SBX_I_ORDER, SBX_WARN, 0, 1, -1);
}

/* ---- .air ----------------------------------------------------------------------------- */

#define PARKED "EIN123:A320:J:I:EIDW:EGLL:24000:NUGRA N34:/V/:1200:S:53.42759:-6.26784:242:0:354"

static void test_air(void)
{
    static const char text[] =
        "; Morning wave\n"
        ";\n"
        "; two of them\n"
        "\n"
        "\n"
        ";@ delay=120\n"
        ";@ do=taxi b a 10r\n"
        PARKED " ; B1: north\n"
        ";@ colour=red\n"
        "AWE 1236:H/B763/L:j:v:KTPA::FL180:DCT:remarks: 401:n:53.42:-6.27:0:0:0\n"
        "BAD LINE\n"
        "X:C172:P:V::::::1200:S:53.42:-6.27:0:0:360\n"
        ";@ delay=5\n";
    sbx_air a, b;
    sbx_issues is;
    buf out;
    const sbx_acdef *d;
    size_t n;
    char *file;
    T_CASE("read an .air");
    T_EQ_INT(read_air(text, &a, &is), 0);
    T_EQ_INT(a.n, 5);
    T_EQ_INT(sbx_air_count(&a), 2);
    T_EQ_INT(is.errors, 2);
    T_ASSERT(has_text(&is, T(sweatbox_air_read_callsign_blank), "AWE1236"));
    T_ASSERT(has_text(&is, T(sweatbox_air_read_bad_fields), "BAD LINE") && has_text(&is, T(sweatbox_air_read_nothing_after)));
    T_EQ_STR(a.e[0].text, "Morning wave\n\ntwo of them");
    d = &a.e[1].ac;
    T_EQ_STR(d->callsign, "EIN123");
    T_EQ_STR(d->type, "A320");
    T_ASSERT(d->engine == 'J' && d->rules == 'I' && d->cruise_ft == 24000 && d->squawk == 1200 && d->mode == 'S');
    T_EQ_STR(d->dep, "EIDW");
    T_EQ_STR(d->arr, "EGLL");
    T_EQ_STR(d->route, "NUGRA N34");
    T_EQ_STR(d->remarks, "/V/");
    T_ASSERT(d->pos.lat == 53.42759 && d->pos.lon == -6.26784 && d->alt_ft == 242 && d->speed_kt == 0 && d->heading == 354);
    T_EQ_STR(d->note, "B1: north");
    T_ASSERT(d->delay_s == 120 && d->ncmd == 1 && d->resolved && a.e[1].line == 8);
    T_EQ_STR(d->cmd[0], "taxi b a 10r");
    T_EQ_STR(a.e[2].text, "@ colour=red");
    d = &a.e[3].ac;
    T_EQ_STR(d->callsign, "AWE1236");
    T_ASSERT(d->cruise_ft == 18000 && d->squawk == 401 && d->mode == 'N' && d->heading == 360 && d->ncmd == 0);
    sbx_issues_free(&is);
    buf_init(&out, SBX_FILE_MAX);
    T_EQ_INT(sbx_air_write(&a, &out, &is), 0);
    T_EQ_INT(refused_air(&out), 0);
    T_ASSERT(has_text(&is, TN(sweatbox_air_write_no_airports, 1), 1, "AWE1236")); /* it is empty */
    sbx_issues_free(&is);
    buf_putc(&out, '\0');
    T_EQ_STR(out.p, "; Morning wave\r\n;\r\n; two of them\r\n;@ delay=120\r\n;@ do=taxi b a 10r\r\n" PARKED
                    " ; B1: north\r\n\r\n;@ colour=red\r\nAWE1236:H/B763/L:J:V:KTPA::18000:DCT:remarks:0401:N:53.42000:-6.27000:0:0:360\r\n"
                    "\r\n; BAD LINE\r\n; X:C172:P:V::::::1200:S:53.42:-6.27:0:0:360\r\n");
    T_EQ_INT(sbx_air_read(slice_make(out.p, out.len - 1u), &b, &is), 0);
    T_EQ_INT(is.n, 0);
    T_ASSERT(sbx_air_equal(&a, &b));
    sbx_air_free(&b);
    T_EQ_INT(sbx_air_copy(&b, &a), 0);
    T_ASSERT(sbx_air_equal(&a, &b));
    b.e[1].ac.squawk = 1;
    T_ASSERT(!sbx_air_equal(&a, &b));
    sbx_air_free(&b);

    T_CASE("edit a scenario");
    T_EQ_INT(sbx_air_insert(&a, 0, &a.e[1].ac), 0); /* one of its own */
    T_EQ_STR(a.e[0].ac.cmd[0], "taxi b a 10r");
    T_ASSERT(a.e[0].ac.cmd[0] != a.e[2].ac.cmd[0]);
    T_EQ_INT(sbx_air_move(&a, 0, 4), 0);
    T_EQ_STR(a.e[4].ac.callsign, "EIN123");
    T_EQ_INT(sbx_air_move(&a, 4, 1), 0);
    T_EQ_STR(a.e[1].ac.callsign, "EIN123");
    T_EQ_INT(sbx_air_insert_text(&a, a.n, "last"), 0);
    T_EQ_STR(a.e[a.n - 1u].text, "last");
    T_ASSERT(sbx_air_insert_text(&a, a.n + 1u, "") == -1 && sbx_air_move(&a, 0, a.n) == -1);
    sbx_air_remove(&a, 1);
    sbx_air_remove(&a, a.n - 1u);
    T_EQ_INT(a.n, 5);
    T_EQ_INT(sbx_acdef_add_cmd(&a.e[1].ac, "  sg "), 0);
    T_EQ_STR(a.e[1].ac.cmd[1], "sg");
    T_EQ_INT(sbx_acdef_add_cmd(&a.e[1].ac, " "), -1);
    sbx_acdef_remove_cmd(&a.e[1].ac, 0);
    T_ASSERT(a.e[1].ac.ncmd == 1 && strcmp(a.e[1].ac.cmd[0], "sg") == 0);
    a.e[1].ac.resolved = 0;
    T_EQ_INT(sbx_air_write(&a, &out, &is), -1);
    T_ASSERT(is.errors == 1 && is.v[0].surface == 1);
    sbx_issues_free(&is);
    sbx_air_free(&a);

    T_CASE("the scenario file");
    file = slurp(DIR_FIX "EIDW.air", &n);
    T_EQ_INT(sbx_air_read(slice_make(file, n), &a, &is), 0);
    T_ASSERT(is.n == 0 && sbx_air_count(&a) >= 5);
    buf_reset(&out);
    T_EQ_INT(sbx_air_write(&a, &out, NULL), 0);
    T_ASSERT(out.len == n && memcmp(out.p, file, n) == 0);
    T_EQ_INT(refused_air(&out), 0);
    {
        sbx_apt apt;
        load("EIDW.apt", &apt);
        sbx_air_check(&a, &apt, &is);
        T_EQ_INT(is.n, 0);
        sbx_apt_free(&apt);
    }
    sbx_issues_free(&is);
    sbx_air_free(&a);
    T_EQ_INT(read_air("", &a, NULL), 0);
    T_EQ_INT(a.n, 0);
    sbx_air_free(&a);
    free(file);
    buf_free(&out);
}

static void test_place(void)
{
    sbx_apt a;
    sbx_acdef d;
    sbx_air s;
    sbx_issues is;
    sbx_runway r;
    sbx_pt mid;
    char err[120] = "", want[120];
    int i;
    T_CASE("place");
    load("EIDW.apt", &a);
    sbx_acdef_init(&d);
    T_EQ_STR(d.type, "C172");
    T_ASSERT(d.engine == 'P' && d.squawk == 1200 && !d.resolved);
    T_EQ_INT(sbx_place_parking(&d, &a, "ga10", TEXT_ENGLISH, err, sizeof err), 0);
    T_ASSERT(d.resolved && d.alt_ft == 242 && d.speed_kt == 0 && d.at == SBX_AT_PARKING);
    T_EQ_STR(d.at_name, "GA10");
    i = sbx_apt_find(&a, SBX_PARKING, "101", NULL); /* taxiway F is west of it: nose to the east */
    T_EQ_INT(sbx_place_parking(&d, &a, "101", TEXT_ENGLISH, err, sizeof err), 0);
    T_ASSERT(i >= 0 && d.pos.lat == a.s[i].pt[0].lat && fabs(sbx_angle(d.heading, 90)) < 20);
    if (i >= 0) {
        a.s[i].have_heading = 1;
        a.s[i].heading = 359;
        T_EQ_INT(sbx_place_parking(&d, &a, "101", TEXT_ENGLISH, err, sizeof err), 0);
        T_ASSERT(near(d.heading, 0.5, 1e-9)); /* magnetic */
    }
    T_EQ_INT(sbx_place_parking(&d, &a, "999", TEXT_ENGLISH, err, sizeof err), -1);
    text_snprintf(want, sizeof want, TE(sweatbox_place_no_stand), "999");
    T_EQ_STR(err, want);
    d.engine = 'J';
    T_EQ_INT(sbx_place_final(&d, &a, "28l", 8, TEXT_ENGLISH, err, sizeof err), 0);
    T_EQ_INT(sbx_apt_runway(&a, "28L", &r), 0);
    T_ASSERT(near(sbx_dist_nm(d.pos, r.threshold), 8, 0.001) && near(d.alt_ft, 242 + 8 * 318.4, 1));
    T_ASSERT(near(d.heading, 276.7, 0.4) && d.speed_kt > 150 && d.speed_kt < 200);
    T_ASSERT(sbx_place_final(&d, &a, "9", 8, TEXT_ENGLISH, err, sizeof err) == -1 &&
             sbx_place_final(&d, &a, "28L", 501, TEXT_ENGLISH, err, sizeof err) == -1);
    T_EQ_INT(sbx_place_radial(&d, &a, 200, 6, 1500, TEXT_ENGLISH, err, sizeof err), 0);
    T_EQ_INT(sbx_apt_centre(&a, &mid), 0);
    T_ASSERT(near(sbx_bearing(mid, d.pos), 198.5, 0.05) && near(sbx_dist_nm(mid, d.pos), 6, 0.001));
    T_ASSERT(d.heading == 20 && d.alt_ft == 1500 && d.speed_kt > 0);
    T_EQ_INT(sbx_place_radial(&d, &a, 361, 6, 1500, TEXT_ENGLISH, err, sizeof err), -1);

    T_CASE("resolve");
    sbx_air_init(&s);
    sbx_acdef_free(&d);
    sbx_acdef_init(&d);
    memcpy(d.callsign, "EIABC", 6);
    d.at = SBX_AT_PARKING;
    memcpy(d.at_name, "101", 4);
    T_EQ_INT(sbx_air_insert(&s, 0, &d), 0);
    d.at = SBX_AT_FINAL;
    memcpy(d.at_name, "16", 3);
    d.at_nm = 4;
    d.have_speed = 1;
    d.speed_kt = 99;
    T_EQ_INT(sbx_air_insert(&s, 1, &d), 0);
    d.at = SBX_AT_RADIAL;
    d.at_bearing = 90;
    d.have_speed = 0;
    T_EQ_INT(sbx_air_insert(&s, 2, &d), 0);
    d.at = SBX_AT_POSITION;
    d.pos = mid;
    T_EQ_INT(sbx_air_insert(&s, 3, &d), 0);
    d.at = SBX_AT_PARKING;
    T_EQ_INT(sbx_air_insert(&s, 4, &d), 0);
    sbx_issues_init(&is);
    T_EQ_INT(sbx_air_resolve(&s, &a, &is), 1);
    T_ASSERT(is.n == 1 && is.v[0].code == SBX_I_PLACE && is.v[0].surface == 4 && is.v[0].severity == SBX_ERROR);
    T_ASSERT(s.e[0].ac.resolved && s.e[0].ac.alt_ft == 242);
    T_ASSERT(s.e[1].ac.speed_kt == 99 && near(s.e[1].ac.alt_ft, 242 + 4 * 318.4, 1));
    T_ASSERT(s.e[2].ac.alt_ft == 1200 && s.e[2].ac.heading == 270);
    T_ASSERT(s.e[3].ac.resolved && s.e[3].ac.alt_ft == 242 && s.e[3].ac.speed_kt == 0);
    sbx_issues_free(&is);
    sbx_air_free(&s);
    sbx_apt_free(&a);
}

static void want_air(const char *text, int code, int severity, int entry, int point, int other)
{
    sbx_air a;
    sbx_apt apt;
    sbx_issues is;
    const sbx_issue *i;
    load("EIDW.apt", &apt);
    T_EQ_INT(read_air(text, &a, &is), 0);
    T_EQ_INT(is.n, 0);
    sbx_air_check(&a, &apt, &is);
    i = find_code(&is, code);
    t_checks++;
    if (i == NULL)
        t_fail(__FILE__, __LINE__, "no issue with code %d", code);
    else if (i->severity != severity || i->surface != entry || i->point != point || i->other != other)
        t_fail(__FILE__, __LINE__, "code %d has severity %d entry %d point %d other %d: %s", code, i->severity, i->surface,
               i->point, i->other, i->text);
    sbx_issues_free(&is);
    sbx_air_free(&a);
    sbx_apt_free(&apt);
}

static void test_air_codes(void)
{
    sbx_air a;
    sbx_issues is;
    T_CASE("codes of a scenario");
    want_air(PARKED "\n" PARKED "\n", SBX_I_CALLSIGN_TWICE, SBX_ERROR, 1, -1, 0);
    want_air("; x\n" PARKED "\nEIN4:A320:J:I:EIDW:EGLL:0:::1200:S:53.42760:-6.26784:242:0:354\n", SBX_I_SAME_SPOT, SBX_WARN, 2,
             -1, 1);
    want_air("EIN4:A320:J:I:EIDW:EGLL:0:::1200:S:53.42760:-6.26784:0:0:354\n", SBX_I_BELOW_FIELD, SBX_INFO, 0, -1, -1);
    want_air("EIN4:A320:J:I:EIDW:EGLL:0:::1200:S:53.44:-6.30:242:0:354\n", SBX_I_NO_SURFACE, SBX_WARN, 0, -1, -1);
    want_air("EIN4:A320:J:I:EIDW:EGLL:0:::1200:S:53.44:-6.30:5000:0:354\n", SBX_I_SPEED, SBX_WARN, 0, -1, -1);
    want_air("EIN4:A320:J:I:EIDW:EGLL:0:::1200:S:33.44:-6.30:5000:200:354\n", SBX_I_AIRPORT, SBX_WARN, -1, -1, -1);
    want_air(";@ do=sg\n;@ do=in 5 fly away\n;@ do=jump\n" PARKED "\n", SBX_I_COMMAND, SBX_WARN, 0, 2, -1);
    T_EQ_INT(read_air(PARKED "\n", &a, &is), 0);
    a.e[0].ac.callsign[0] = 'e';
    sbx_air_check(&a, NULL, &is);
    T_ASSERT(is.n == 1 && is.v[0].code == SBX_I_CALLSIGN_BAD && is.v[0].surface == 0 && is.v[0].severity == SBX_ERROR);
    sbx_issues_free(&is);
    sbx_air_free(&a);
}

/* ---- as much as a file can hold ------------------------------------------------------- */

static void test_hostile(void)
{
    static const char *const lines[] = {"[", "[RUNWAY 9/27]\n", "[TAXIWAY A]\n1.0 1.0\n1.0 1.1\n", "[PARKING 1]\n1.0 1.0\n", ";\n",
        "1.0 1.0\n", "::::::::::::::::\n", "A1:C:P:V::::::1200:S:1:1:0:0:1\n", "\n", ";@ do=sg\n", "x=y\n", "\r", ";@ do=a\nx\n",
        "icao=\n", "[HOLD A]\n1.0 1.0\n"};
    size_t i, n;
    char *b = malloc(SBX_FILE_MAX + 1u);
    T_CASE("files at the limit");
    for (i = 0; b != NULL && i < sizeof lines / sizeof lines[0]; i++) {
        sbx_apt a;
        sbx_air s;
        sbx_issues is;
        size_t k = strlen(lines[i]);
        for (n = 0; n + k <= SBX_FILE_MAX; n += k)
            memcpy(b + n, lines[i], k);
        sbx_issues_init(&is);
        if (sbx_apt_read(slice_make(b, n), &a, &is) == 0) {
            sbx_apt_check(&a, &is);
            sbx_apt_free(&a);
        }
        T_ASSERT(is.n <= 501u);
        sbx_issues_free(&is);
        T_EQ_INT(sbx_air_read(slice_make(b, n), &s, &is), 0);
        T_ASSERT(s.n <= SBX_AIR_MAX_ENTRIES);
        sbx_air_check(&s, NULL, &is);
        sbx_issues_free(&is);
        sbx_air_free(&s);
    }
    if (b != NULL) {
        sbx_apt a;
        memset(b, 'a', SBX_FILE_MAX + 1u);
        T_EQ_INT(sbx_apt_read(slice_make(b, SBX_FILE_MAX + 1u), &a, NULL), -1);
    }
    free(b);
}

/* ---- other people's files ---------------------------------------------------------------- */

static int ends_in(const char *s, const char *end)
{
    size_t n = strlen(s), m = strlen(end);
    return n >= m && strcmp(s + n - m, end) == 0;
}

/* Lines that begin a section, or an aircraft. */
static size_t count_lines(slice t, int sections)
{
    size_t n = 0;
    while (t.n > 0) {
        const char *lf = memchr(t.p, '\n', t.n);
        size_t k = lf ? (size_t)(lf - t.p) + 1u : t.n;
        slice l = slice_make(t.p, k);
        t = slice_drop(t, k);
        n += sections ? l.p[0] == '[' : l.p[0] != ';' && memchr(l.p, ':', l.n) != NULL;
    }
    return n;
}

static void corpus_apt(const char *path, slice text)
{
    sbx_apt a, j, r;
    sbx_issues is;
    buf out, two;
    sbx_issues_init(&is);
    buf_init(&out, SBX_FILE_MAX);
    buf_init(&two, SBX_FILE_MAX);
    if (sbx_apt_read(text, &a, &is) != 0) {
        t_fail(__FILE__, __LINE__, "%s: not read", path);
    } else {
        if (is.errors != 0 || a.ns != count_lines(text, 1))
            t_fail(__FILE__, __LINE__, "%s: %d errors, %d of %d sections", path, is.errors, (int)a.ns,
                   (int)count_lines(text, 1));
        T_EQ_INT(sbx_apt_write(&a, &out, NULL), 0);
        if (refused_apt(&out) != 0)
            t_fail(__FILE__, __LINE__, "%s: line %d of what was written", path, refused_apt(&out));
        T_EQ_INT(sbx_apt_copy(&j, &a), 0);
        T_ASSERT(sbx_apt_join(&j, -1) >= 0);
        T_EQ_INT(sbx_apt_read(buf_slice(&out), &r, NULL), 0);
        T_ASSERT(sbx_apt_equal(&j, &r)); /* the same, with its intersections */
        T_EQ_INT(sbx_apt_write(&r, &two, NULL), 0);
        T_ASSERT(out.len == two.len && memcmp(out.p, two.p, out.len) == 0);
        sbx_apt_free(&r);
        /* through openfsd's format */
        buf_reset(&out);
        buf_reset(&two);
        T_EQ_INT(sbx_airport_write(&a, &out), 0);
        T_EQ_INT(sbx_airport_read(buf_slice(&out), &r, NULL, NULL), 0);
        T_ASSERT(sbx_apt_equal(&j, &r));
        T_EQ_INT(sbx_airport_write(&r, &two), 0);
        T_ASSERT(out.len == two.len && memcmp(out.p, two.p, out.len) == 0);
        sbx_apt_free(&a);
        sbx_apt_free(&j);
        sbx_apt_free(&r);
    }
    sbx_issues_free(&is);
    buf_free(&out);
    buf_free(&two);
}

static void corpus_air(const char *path, slice text)
{
    sbx_air a, r;
    sbx_issues is;
    buf out;
    sbx_issues_init(&is);
    buf_init(&out, SBX_FILE_MAX);
    T_EQ_INT(sbx_air_read(text, &a, &is), 0);
    if (is.errors != 0 || sbx_air_count(&a) != count_lines(text, 0))
        t_fail(__FILE__, __LINE__, "%s: %d errors, %d of %d aircraft", path, is.errors, (int)sbx_air_count(&a),
               (int)count_lines(text, 0));
    T_EQ_INT(sbx_air_write(&a, &out, NULL), 0);
    if (refused_air(&out) != 0)
        t_fail(__FILE__, __LINE__, "%s: line %d of what was written", path, refused_air(&out));
    T_EQ_INT(sbx_air_read(buf_slice(&out), &r, NULL), 0);
    T_ASSERT(sbx_air_equal(&a, &r));
    sbx_air_free(&r);
    buf_reset(&out);
    T_EQ_INT(sbx_scenario_write(&a, &out), 0);
    T_EQ_INT(sbx_scenario_read(buf_slice(&out), &r, NULL, NULL), 0);
    T_ASSERT(sbx_air_equal(&a, &r));
    sbx_air_free(&a);
    sbx_air_free(&r);
    sbx_issues_free(&is);
    buf_free(&out);
}

static void test_corpus(void)
{
    static char todo[256][512];
    const char *top = getenv("OPENFSD_SWEATBOX_CORPUS");
    size_t n = 0, i;
    int apts = 0, airs = 0;
    T_CASE("corpus");
    if (top == NULL || top[0] == '\0')
        return;
    snprintf(todo[n++], sizeof todo[0], "%s", top);
    for (i = 0; i < n; i++) {
        DIR *d = opendir(todo[i]);
        struct dirent *e;
        while (d != NULL && (e = readdir(d)) != NULL) {
            char path[512];
            DIR *sub;
            if (e->d_name[0] == '.' ||
                (size_t)snprintf(path, sizeof path, "%s/%s", todo[i], e->d_name) >= sizeof path)
                continue;
            if (ends_in(path, ".apt") || ends_in(path, ".air")) {
                size_t len;
                char *b = slurp(path, &len);
                if (ends_in(path, ".apt")) {
                    corpus_apt(path, slice_make(b, len));
                    apts++;
                } else {
                    corpus_air(path, slice_make(b, len));
                    airs++;
                }
                free(b);
            } else if (n < 256 && (sub = opendir(path)) != NULL) {
                closedir(sub);
                memcpy(todo[n++], path, sizeof path);
            }
        }
        if (d != NULL)
            closedir(d);
    }
    printf("  corpus: %d .apt, %d .air\n", apts, airs);
    T_ASSERT(apts + airs > 0);
}

void suite_sbx_files(void)
{
    test_geo();
    test_magvar();
    test_apt_read();
    test_apt_lenient();
    test_apt_export();
    test_join();
    test_big();
    test_same_names();
    test_apt_codes();
    test_air();
    test_place();
    test_air_codes();
    test_hostile();
    test_corpus();
}

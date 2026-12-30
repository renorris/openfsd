/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The winds aloft from a weather service (src/app/winds.c). The source is never the real one: curl is this very program, which main()
 * turns into winds_fake_curl, or the installed curl against an HTTP server in this process. What either of them gives is a small file
 * of tests/fixtures/sweatbox/wind/grib.tsv, for the time that its address asks for. */
#include "app/winds.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "crypto/crypto.h"
#include "harness.h"
#include "http/http.h"
#include "net/child.h"
#include "net/fs.h"
#include "suites.h"
#include "text/server.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#define FIXTURE "tests/fixtures/sweatbox/wind/grib.tsv"
#define PATHS "gfs.{date}/{hour}/f{step}"
#define DIR "build/test-winds"
#define T0 INT64_C(1798545600) /* 2026-12-29 12:00 UTC */
#define H6 INT64_C(21600)

/* ---- the source ---------------------------------------------------------------------------- */

static uint32_t be(const unsigned char *p, int n)
{
    uint32_t v = 0;
    while (n-- > 0)
        v = v << 8 | *p++;
    return v;
}

/* The fixture's file, as if a run that began then gave it for so many hours later. */
static size_t file_for(unsigned char **out, int date, int hour, int step)
{
    char *all = malloc(1u << 20), *line;
    size_t n = 0, at, s;
    FILE *f = fopen(FIXTURE, "rb");
    unsigned char *g = malloc(1u << 20);
    *out = g;
    if (all == NULL || g == NULL || f == NULL)
        exit(9);
    all[fread(all, 1, (1u << 20) - 1u, f)] = '\0';
    fclose(f);
    line = strstr(all, "file\tsecond\t");
    if (line == NULL)
        exit(9);
    line += 12;
    n = base64_decode(slice_make(line, strcspn(line, "\r\n")), g, 1u << 20);
    free(all);
    for (at = 0; at + 16u < n; at += be(g + at + 12, 4))
        for (s = at + 16u; memcmp(g + s, "7777", 4) != 0; s += be(g + s, 4)) {
            if (g[s + 4u] == 1) {
                g[s + 12u] = (unsigned char)(date / 10000 >> 8);
                g[s + 13u] = (unsigned char)(date / 10000 & 255);
                g[s + 14u] = (unsigned char)(date / 100 % 100);
                g[s + 15u] = (unsigned char)(date % 100);
                g[s + 16u] = (unsigned char)hour;
            } else if (g[s + 4u] == 4)
                g[s + 21u] = (unsigned char)step;
        }
    return n;
}

static void index_of(const unsigned char *g, size_t n, buf *out)
{
    size_t at, s, k = 0;
    char line[128];
    for (at = 0; at + 16u < n; at += be(g + at + 12, 4))
        for (s = at + 16u; memcmp(g + s, "7777", 4) != 0; s += be(g + s, 4))
            if (g[s + 4u] == 4) {
                snprintf(line, sizeof line, "%u:%u:d=2026010100:%s:%u mb:12 hour fcst:\n", (unsigned)++k, (unsigned)at,
                         g[s + 9u] == 0 ? "TMP" : g[s + 10u] == 2 ? "UGRD" : "VGRD", (unsigned)be(g + s + 24, 4) / 100u);
                buf_puts(out, line);
            }
}

/* What is at MODE/gfs.20261229/00/f012 and that with .idx: an HTTP status. range: "0-99", "100-", or NULL. */
static int answer(const char *path, const char *range, buf *out)
{
    const char *p = strstr(path, "/gfs.");
    size_t n, from = 0, to;
    unsigned char *g;
    int date, hour, step, idx = strstr(path, ".idx") != NULL, late = strstr(path, "/late/") != NULL;
    if (p == NULL || slice_to_int(slice_make(p + 5, 8), 20260101, 20991231, &date) != 0 ||
        slice_to_int(slice_make(p + 14, 2), 0, 18, &hour) != 0 || slice_to_int(slice_make(p + 18, 3), 0, 255, &step) != 0)
        return 400;
    if (strstr(path, "/none/") != NULL || (late && step < 24))
        return 404;
    if (strstr(path, "/html/") != NULL || (strstr(path, "/page/") != NULL && !idx)) {
        buf_puts(out, "<html>nothing here</html>\n");
        return 200;
    }
    n = file_for(&g, date, hour, strstr(path, "/other/") != NULL ? step + 6 : step);
    if (idx) {
        index_of(g, n, out);
        free(g);
        return 200;
    }
    to = n - 1u;
    if (range != NULL) {
        const char *dash = strchr(range, '-');
        int v = 0;
        if (dash == NULL || slice_to_int(slice_make(range, (size_t)(dash - range)), 0, 1 << 20, &v) != 0)
            return 400;
        from = (size_t)v;
        if (dash[1] != '\0' && slice_to_int(slice_cstr(dash + 1), 0, 1 << 20, &v) == 0)
            to = (size_t)v;
    }
    if (from > to || to >= n)
        return 416;
    buf_put(out, g + from, to - from + 1u);
    free(g);
    return range != NULL ? 206 : 200;
}

/* This program as curl: for each "--url", what is there. */
int winds_fake_curl(int argc, char **argv)
{
    const char *range = NULL;
    int i, status;
    buf b;
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--next") == 0)
            range = NULL;
        else if (strcmp(argv[i], "--range") == 0 && i + 1 < argc)
            range = argv[++i];
        else if (strcmp(argv[i], "--url") == 0 && i + 1 < argc) {
            i++;
            if (strstr(argv[i], "/hang/") != NULL)
                thread_sleep_ms(30000);
            buf_init(&b, 1u << 20);
            status = answer(argv[i], range, &b);
            if (status >= 400)
                return 22;
            fwrite(b.p, 1, b.len, stdout);
            buf_free(&b);
        }
    }
    return 0;
}

/* ---- helpers ---------------------------------------------------------------------------------- */

static long long fake_now;
static long long fake_clock(void) { return fake_now; }

static const char *self(void)
{
#ifdef _WIN32
    static char path[1024];
    if (GetModuleFileNameA(NULL, path, sizeof path) > 0)
        return path;
#endif
    return t_program;
}

static winds *start(loop *l, const char *mode, const char *dir)
{
    char url[128];
    winds_config c;
    winds *w;
    memset(&c, 0, sizeof c);
    snprintf(url, sizeof url, "https://winds.test/%s/" PATHS, mode);
    c.url = url;
    c.curl = self();
    c.dir = dir;
    c.now_ms = fake_clock;
    c.timeout_s = 20;
    w = winds_new(l, &c);
    T_ASSERT(w != NULL);
    return w;
}

/* Asks until it is there, or cannot be had. */
static int get(loop *l, winds *w, int64_t valid)
{
    long long until = loop_now_ms() + 30000;
    const sbx_windgrid *g = NULL;
    int rc;
    while ((rc = winds_get(w, valid, &g)) == 0 && loop_now_ms() < until)
        loop_run_once(l, 20);
    T_EQ_INT(g != NULL, rc == 1);
    if (g != NULL) {
        T_EQ_INT(sbx_windgrid_valid(g), valid);
        T_ASSERT(!sbx_windgrid_part(g));
    }
    sbx_windgrid_drop(g);
    return rc;
}

static winds_stats stats(const winds *w)
{
    winds_stats s;
    winds_get_stats(w, &s);
    return s;
}

static int log_lines;
static char log_want[256];
static void count_log(void *ud, log_level lvl, const char *line)
{
    (void)ud;
    (void)lvl;
    log_lines += strstr(line, log_want) != NULL;
}

/* Count the lines of this text, up to the first value in it. */
static void count_lines(const char *a)
{
    log_lines = 0;
    snprintf(log_want, sizeof log_want, "%.*s", (int)strcspn(a, "%"), a);
    log_set_sink(count_log, NULL);
}

static int there(const char *name)
{
    char path[256];
    FILE *f;
    snprintf(path, sizeof path, DIR "/%s", name);
    f = fopen(path, "rb");
    if (f != NULL)
        fclose(f);
    return f != NULL;
}

static void make(const char *name, const char *text)
{
    char path[256];
    FILE *f;
    snprintf(path, sizeof path, DIR "/%s", name);
    f = fopen(path, "wb");
    T_ASSERT(f != NULL);
    if (f != NULL) {
        fputs(text, f);
        fclose(f);
    }
}

static void remove_one(void *ctx, const char *name)
{
    char path[256];
    (void)ctx;
    snprintf(path, sizeof path, DIR "/%.100s", name);
    (void)remove(path);
}

/* ---- tests ------------------------------------------------------------------------------------------ */

static void test_address(void)
{
    char a[512];
    T_CASE("winds: the address of the forecast for a time");
    winds_address(WINDS_URL_DEFAULT, T0, 0, a, sizeof a);
    T_EQ_STR(a, "https://noaa-gfs-bdp-pds.s3.amazonaws.com/gfs.20261229/00/atmos/gfs.t00z.pgrb2.1p00.f012");
    winds_address(WINDS_URL_DEFAULT, T0, 1, a, sizeof a);
    T_EQ_STR(a, "https://noaa-gfs-bdp-pds.s3.amazonaws.com/gfs.20261228/18/atmos/gfs.t18z.pgrb2.1p00.f018");
    winds_address("https://x.test/{step}/{date}{hour}", T0 + H6, 2, a, sizeof a);
    T_EQ_STR(a, "https://x.test/024/2026122818");
    winds_address("https://x.test/{step}/{date}{hour}", T0, 0, a, 22);
    T_EQ_STR(a, "https://x.test/012/20");

    T_CASE("winds: what an address has to be");
    T_ASSERT(winds_url_problem(WINDS_URL_DEFAULT) == NULL);
    T_ASSERT(winds_url_problem("http://127.0.0.1:8080/{date}{hour}{step}") == NULL);
    T_ASSERT(winds_url_problem("ftp://x.test/{date}{hour}{step}") != NULL);
    T_ASSERT(winds_url_problem("file:///{date}{hour}{step}") != NULL);
    T_ASSERT(winds_url_problem("https://x.test/{date}{hour}") != NULL);
    T_ASSERT(winds_url_problem("https://x.test/{date}{step}") != NULL);
    T_ASSERT(winds_url_problem("https://{date}.test/{hour}{step}") != NULL);
    T_ASSERT(winds_url_problem("https:///{date}{hour}{step}") != NULL);
    T_ASSERT(winds_url_problem("https://me:secret@x.test/{date}{hour}{step}") != NULL);
    T_ASSERT(winds_url_problem("https://x.test/{date} {hour}{step}") != NULL);
    T_ASSERT(winds_url_problem("") != NULL);
}

static void test_fetch(void)
{
    loop *l = loop_new();
    const sbx_windgrid *g;
    winds *w = start(l, "ok", NULL);
    int k;
    T_CASE("winds: a forecast is fetched once, and kept");
    T_EQ_INT(winds_get(w, T0, &g), 0);
    T_EQ_INT(winds_get(w, T0, &g), 0);
    T_EQ_INT(get(l, w, T0), 1);
    T_EQ_INT(get(l, w, T0), 1);
    T_EQ_INT((long long)stats(w).fetched, 1);
    T_ASSERT(stats(w).bytes > 1000);

    T_CASE("winds: one at a time, and the last four");
    T_EQ_INT(winds_get(w, T0 + H6, &g), 0);
    T_EQ_INT(winds_get(w, T0 + 2 * H6, &g), 0);
    for (k = 1; k <= 4; k++) {
        fake_now += 1000;
        T_EQ_INT(get(l, w, T0 + k * H6), 1);
    }
    T_EQ_INT((long long)stats(w).fetched, 5);
    T_EQ_INT(get(l, w, T0 + H6), 1);
    T_EQ_INT((long long)stats(w).fetched, 5);
    T_EQ_INT(get(l, w, T0), 1);
    T_EQ_INT((long long)stats(w).fetched, 6);

    T_CASE("winds: only times that there are");
    T_EQ_INT(winds_get(w, T0 + 60, &g), -1);
    T_EQ_INT(winds_get(w, 0, &g), -1);
    T_EQ_INT(winds_get(w, -H6, &g), -1);
    winds_free(w);

    T_CASE("winds: a run that is not there: the one before it");
    w = start(l, "late", NULL);
    T_EQ_INT(get(l, w, T0), 1);
    T_EQ_INT((long long)stats(w).fetched, 1);
    winds_free(w);
    loop_free(l);
}

static void test_failing(void)
{
    static const char *const bad[] = {"none", "html", "page", "other"};
    loop *l = loop_new();
    winds *w;
    size_t i;
    log_set_level(LOG_INFO);
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        T_CASE("winds: no forecast, no index, no GRIB, one for another time");
        count_lines(TE(server_winds_log_failing));
        w = start(l, bad[i], NULL);
        T_EQ_INT(stats(w).up, 1);
        T_EQ_INT(get(l, w, T0), -1);
        T_EQ_INT((long long)stats(w).failed, 1);
        T_EQ_INT(stats(w).up, 0);

        T_CASE("winds: a pause, longer each time, and said once");
        fake_now += WINDS_PAUSE_MS - 1;
        T_EQ_INT(get(l, w, T0), -1);
        T_EQ_INT((long long)stats(w).failed, 1);
        fake_now += 1;
        T_EQ_INT(get(l, w, T0), -1);
        T_EQ_INT((long long)stats(w).failed, 2);
        fake_now += 2 * WINDS_PAUSE_MS - 1;
        T_EQ_INT(get(l, w, T0 + H6), -1);
        T_EQ_INT((long long)stats(w).failed, 2);
        fake_now += 1;
        T_EQ_INT(get(l, w, T0 + H6), -1);
        T_EQ_INT((long long)stats(w).failed, 3);
        T_EQ_INT(log_lines, 1);
        winds_free(w);
    }

    T_CASE("winds: without curl");
    {
        winds_config c;
        memset(&c, 0, sizeof c);
        c.curl = "";
        c.now_ms = fake_clock;
        count_lines(TE(server_winds_log_failing));
        w = winds_new(l, &c);
        T_ASSERT(w != NULL);
        T_EQ_INT(log_lines, 0); /* who has no sweatbox session need not know */
        T_EQ_INT(get(l, w, T0), -1);
        T_EQ_INT(log_lines, 1);
        winds_free(w);

        T_CASE("winds: off");
        c.url = "off";
        w = winds_new(l, &c);
        T_ASSERT(w != NULL);
        T_EQ_INT(get(l, w, T0), -1);
        T_EQ_INT((long long)stats(w).failed, 0);
        T_EQ_INT(log_lines, 1);
        winds_free(w);
    }
    log_set_sink(NULL, NULL);
    log_set_level(LOG_ERROR);

    T_CASE("winds: stopped while it waits for the source");
    {
        const sbx_windgrid *g;
        long long t = loop_now_ms();
        w = start(l, "hang", NULL);
        T_EQ_INT(winds_get(w, T0, &g), 0);
        winds_stop(w);
        T_EQ_INT(winds_get(w, T0, &g), -1);
        T_EQ_INT((long long)stats(w).failed, 0);
        winds_free(w);
        T_ASSERT(loop_now_ms() - t < 15000);
    }
    loop_free(l);
}

static void test_disk(void)
{
    loop *l = loop_new();
    winds *w;
    T_CASE("winds: what was fetched is there after the next start");
    (void)fs_mkdir(DIR);
    (void)fs_list_dir(DIR, remove_one, NULL);
    make("winds-2026122700.grib2", "old");
    make("winds-2026122800.grib2", "not so old");
    make("winds-2026122700.grib2.bak", "not ours");
    make("winds-20261227.grib2", "nor this");
    w = start(l, "ok", DIR);
    T_EQ_INT(get(l, w, T0), 1);
    T_EQ_INT(get(l, w, T0 + H6), 1);
    winds_free(w);
    T_EQ_INT(there("winds-2026122912.grib2"), 1);
    T_EQ_INT(there("winds-2026122918.grib2"), 1);
    T_EQ_INT(there("winds-2026122918.grib2.new"), 0);
    w = start(l, "none", DIR);
    T_EQ_INT(get(l, w, T0), 1);
    T_EQ_INT(get(l, w, T0 + H6), 1);
    T_EQ_INT((long long)stats(w).from_disk, 2);
    T_EQ_INT((long long)stats(w).fetched, 0);
    T_EQ_INT(get(l, w, T0 + 2 * H6), -1);
    winds_free(w);

    T_CASE("winds: files of days ago go, and no others");
    T_EQ_INT(there("winds-2026122700.grib2"), 0);
    T_EQ_INT(there("winds-2026122800.grib2"), 1);
    T_EQ_INT(there("winds-2026122700.grib2.bak"), 1);
    T_EQ_INT(there("winds-20261227.grib2"), 1);

    T_CASE("winds: a damaged file is fetched again");
    make("winds-2026122912.grib2", "GRIB");
    w = start(l, "ok", DIR);
    T_EQ_INT(get(l, w, T0), 1);
    T_EQ_INT((long long)stats(w).from_disk, 0);
    T_EQ_INT((long long)stats(w).fetched, 1);
    winds_free(w);
    w = start(l, "none", DIR);
    T_EQ_INT(get(l, w, T0), 1);
    winds_free(w);

    T_CASE("winds: if the system gives no thread, there are none, and the loop does not wait for the source");
    w = start(l, "ok", NULL);
    thread_start_allow(0);
    T_EQ_INT(get(l, w, T0), -1);
    T_EQ_INT((long long)stats(w).fetched, 0);
    thread_start_allow(-1);
    T_EQ_INT(get(l, w, T0), 1);
    winds_free(w);

    T_CASE("winds: a folder that cannot be written: without it");
    w = start(l, "ok", DIR "/winds-20261227.grib2/x");
    T_EQ_INT(get(l, w, T0), 1);
    winds_free(w);
    (void)fs_list_dir(DIR, remove_one, NULL);
    loop_free(l);
}

typedef struct {
    int requests, whole, bad;
} source;

static void serve(void *ctx, http_req *r)
{
    source *s = ctx;
    slice p = http_path(r), g = http_header(r, "Range");
    char path[256], range[64];
    int status;
    buf b;
    s->requests++;
    s->bad += !slice_has_prefix(http_header(r, "User-Agent"), "curl/") || http_header(r, "Referer").n || http_header(r, "Cookie").n;
    snprintf(path, sizeof path, "%.*s", (int)(p.n < 200u ? p.n : 200u), p.p);
    snprintf(range, sizeof range, "%.*s", (int)(g.n < 60u ? g.n : 60u), g.n ? g.p : "");
    s->whole += g.n == 0 && strstr(path, ".idx") == NULL; /* the whole file is not fetched */
    buf_init(&b, 1u << 20);
    status = answer(path, g.n ? range + strcspn(range, "0123456789") : NULL, &b);
    http_respond(r, status, "application/octet-stream", NULL, b.len ? b.p : "", b.len);
    buf_free(&b);
}

static void test_real_curl(void)
{
    loop *l = loop_new();
    http_config hc;
    http_server *h;
    winds_config c;
    winds *w;
    source src;
    char path[1024], url[128];
    int port = 0;
    T_CASE("winds: the installed curl against a server here");
    if (child_find("curl", path, sizeof path) != 0) {
        fprintf(stderr, "winds: curl is not installed: its cases are skipped\n");
        loop_free(l);
        return;
    }
#ifndef _WIN32
    (void)setenv("no_proxy", "127.0.0.1", 1);
#endif
    memset(&src, 0, sizeof src);
    http_config_defaults(&hc);
    hc.listen_addr = "127.0.0.1:0";
    hc.handler = serve;
    hc.ctx = &src;
    h = http_start(&hc, l, &port);
    T_ASSERT(h != NULL);
    snprintf(url, sizeof url, "http://127.0.0.1:%d/late/" PATHS, port);
    memset(&c, 0, sizeof c);
    c.url = url;
    c.timeout_s = 10;
    c.now_ms = fake_clock;
    w = winds_new(l, &c);
    T_ASSERT(w != NULL);
    T_EQ_INT(get(l, w, T0), 1);
    T_ASSERT(src.requests >= 4); /* two that are not there, an index, and the pieces */
    T_EQ_INT(src.whole, 0);
    T_EQ_INT(src.bad, 0);
    http_stop(h);
    T_EQ_INT(get(l, w, T0 + H6), -1); /* nobody listens there any more */
    T_EQ_INT((long long)stats(w).failed, 1);
    winds_free(w);
    loop_free(l);
}

void suite_winds(void)
{
    fake_now = 1000000;
    log_set_level(LOG_ERROR);
    test_address();
    test_fetch();
    test_failing();
    test_disk();
    test_real_curl();
    log_set_level(LOG_INFO);
}

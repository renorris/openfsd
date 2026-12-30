/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Weather reports (src/app/metar.c) and the child processes under them
 * (src/net/child.c). The source is never the real one: curl is this very
 * program, which main() turns into metar_fake_curl, or the installed curl
 * against an HTTP server in this process. */
#include "app/metar.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "client/client.h"
#include "core/log.h"
#include "fsd_client.h"
#include "harness.h"
#include "http/http.h"
#include "net/child.h"
#include "store/store.h"
#include "suites.h"
#include "text/server.h"
#include "transport/driver.h"
#include "v2srv/v2srv.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

#define FAKE_URL "https://weather.test/stations/{station}.TXT"
#define EIDW_REPORT "EIDW 231230Z 28012KT 9999 FEW025 SCT040 12/07 Q1014 NOSIG"

#define HIGH_FD 100 /* test_leaks puts descriptors here */
#define SANITIZED 0
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#undef SANITIZED
#define SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#undef SANITIZED
#define SANITIZED 1
#endif
#endif

/* ---- the fake curl -------------------------------------------------------------------- */

static void out_words(const char *station, const char *const *w)
{
    printf("%s 231230Z", station);
    for (; *w; w++)
        printf(" %s", *w);
    printf("\n200");
}

/* Behaves by the station in its last argument, the url. */
int metar_fake_curl(int argc, char **argv)
{
    const char *url = argv[argc - 1], *dot = strstr(url, ".TXT");
    char st[5] = "";
    int i;
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (dot != NULL && dot - url >= 4)
        memcpy(st, dot - 4, 4);
#define IS(x) (strcmp(st, x) == 0)
    if (IS("ZZZZ")) {
        printf("\n404");
        return 22;
    } else if (IS("DOWN") || IS("DWN2") || IS("DWN3")) {
        printf("\n503");
        return 22;
    } else if (IS("ODD1") || IS("ODD2")) {
        printf("\n400");
        return 22;
    } else if (IS("SLSH") || IS("SLS2") || IS("SLS3")) { /* the default source, for a station it does not have */
        printf("<html>moved</html>\n\n301 %s/", url);
    } else if (IS("MOVD")) {
        printf("\n301 https://weather.test/elsewhere/");
    } else if (IS("BUSY")) {
        printf("\n429");
        return 22;
    } else if (IS("NONE")) {
        printf("\n200");
    } else if (IS("NDNS")) {
        printf("\n000");
        return 6;
    } else if (IS("HANG")) {
        printf("HANG 2312");
        fflush(stdout);
        thread_sleep_ms(30000);
    } else if (IS("SLOW")) {
        thread_sleep_ms(300);
        printf("SLOW 231230Z 09003KT\n\n200");
    } else if (IS("HTML")) {
        printf("<!DOCTYPE html>\n<title>HTML 231230Z</title>\nHTML is not a report\n\n200");
    } else if (IS("LONG")) {
        for (i = 0; i < 100000; i++)
            printf("LONG LONG ");
        printf("\n200");
    } else if (IS("WIDE")) {
        printf("WIDE 231230Z");
        for (i = 0; i < 1000; i++)
            printf(" WORD%d", i);
        printf("\n\n200");
    } else if (IS("CTRL")) {
        printf("CTRL 231230Z 28012KT\x07 9999:\x1b[31m\t RMK A:B\xc3\xa9 C\r\n#TMserver:X:forged\r\n\n200");
    } else if (IS("CRSH")) {
#ifndef _WIN32
        raise(SIGKILL);
#endif
        return 3;
    } else if (IS("ARGS")) {
        const char *w[32];
        for (i = 1; i < argc && i < 31; i++)
            w[i - 1] = argv[i];
        w[i - 1] = NULL;
        out_words(st, w);
#ifndef _WIN32
    } else if (IS("ENVS")) {
        out_words(st, (const char *const *)environ);
    } else if (IS("FDSS")) {
        int low = 0, high = 0;
        for (i = 3; i < 4096; i++)
            *(i < HIGH_FD ? &low : &high) += fcntl(i, F_GETFD) >= 0;
        if (SANITIZED)
            low = 0; /* the sanitizer's runtime opens one of its own */
        printf("FDSS 231230Z %d LOW %d HIGH\n\n200", low, high);
#endif
    } else if (IS("EIDW")) {
        printf("2026/12/23 12:30\n" EIDW_REPORT "\n\n200 ");
    } else {
        printf("%s 231230Z 00000KT\n\n200", st);
    }
    return 0;
}

/* ---- helpers -------------------------------------------------------------------------- */

static long long fake_now;
static long long fake_clock(void) { return fake_now; }

typedef struct {
    int answers, reports;
    char text[METAR_TEXT_MAX + 1u];
} got;

static void on_answer(void *ud, const char *text)
{
    got *g = ud;
    g->answers++;
    g->text[0] = '\0';
    if (text != NULL) {
        g->reports++;
        T_ASSERT(strlen(text) <= METAR_TEXT_MAX);
        snprintf(g->text, sizeof g->text, "%s", text);
    }
}

static const char *self(void)
{
#ifdef _WIN32
    static char path[1024];
    if (GetModuleFileNameA(NULL, path, sizeof path) > 0)
        return path;
#endif
    return t_program;
}

static metar *start(loop *l, int timeout_s)
{
    metar_config c;
    metar *m;
    memset(&c, 0, sizeof c);
    c.url = FAKE_URL;
    c.curl = self();
    c.timeout_s = timeout_s;
    c.now_ms = fake_clock;
    m = metar_new(l, &c);
    T_ASSERT(m != NULL);
    return m;
}

static void wait_answers(loop *l, const got *g, int n)
{
    long long until = loop_now_ms() + 20000;
    while (g->answers < n && loop_now_ms() < until)
        loop_run_once(l, 20);
    T_EQ_INT(g->answers, n);
}

/* Ask and wait: the report, or "" for none. */
static const char *ask(loop *l, metar *m, const char *station)
{
    static got g;
    memset(&g, 0, sizeof g);
    metar_lookup(m, station, on_answer, &g);
    wait_answers(l, &g, 1);
    return g.text;
}

static int started(const metar *m)
{
    metar_stats st;
    metar_get_stats(m, &st);
    return (int)st.started;
}

static int is_up(const metar *m)
{
    metar_stats st;
    metar_get_stats(m, &st);
    return st.up;
}

static void no_children(void)
{
#ifndef _WIN32
    errno = 0;
    T_EQ_INT(waitpid(-1, NULL, WNOHANG), -1);
    T_EQ_INT(errno, ECHILD); /* none running, none dead and not waited for */
#endif
}

static int log_lines;
static char log_want[2][256];
static void count_log(void *ud, log_level lvl, const char *line)
{
    (void)ud;
    (void)lvl;
    if (strstr(line, log_want[0]) != NULL || strstr(line, log_want[1]) != NULL)
        log_lines++;
}

/* Count the lines of these two texts, up to the first value in them. */
static void count_lines(const char *a, const char *b)
{
    log_lines = 0;
    snprintf(log_want[0], sizeof log_want[0], "%.*s", (int)strcspn(a, "%"), a);
    snprintf(log_want[1], sizeof log_want[1], "%.*s", (int)strcspn(b, "%"), b);
    log_set_sink(count_log, NULL);
}

/* ---- pure parts ----------------------------------------------------------------------- */

static int parse(const char *body, const char *station, char *out)
{
    return metar_parse(slice_cstr(body), station, out);
}

static void test_parse(void)
{
    char out[METAR_TEXT_MAX + 1u];
    T_CASE("metar: a report in the source's answer");
    T_EQ_INT(parse("2026/12/23 12:30\n" EIDW_REPORT "\n", "EIDW", out), 0);
    T_EQ_STR(out, EIDW_REPORT);
    T_EQ_INT(parse("METAR EIDW 231230Z AUTO 28012KT\r\n", "EIDW", out), 0);
    T_EQ_STR(out, "EIDW 231230Z AUTO 28012KT");
    T_EQ_INT(parse("SPECI COR EIDW 231230Z 28012KT", "EIDW", out), 0);
    T_EQ_STR(out, "EIDW 231230Z 28012KT");
    T_EQ_INT(parse("EIDW 231230Z", "EIDW", out), 0);
    T_EQ_STR(out, "EIDW 231230Z");

    T_CASE("metar: not a report of that station");
    T_EQ_INT(parse("", "EIDW", out), -1);
    T_EQ_INT(parse("\n\n\n", "EIDW", out), -1);
    T_EQ_INT(parse("EIDW", "EIDW", out), -1);
    T_EQ_INT(parse("EGLL 231230Z 28012KT\n", "EIDW", out), -1);
    T_EQ_INT(parse("EIDWX 231230Z 28012KT\n", "EIDW", out), -1);
    T_EQ_INT(parse("EIDW 23123Z 28012KT\n", "EIDW", out), -1);
    T_EQ_INT(parse("EIDW 2312300 28012KT\n", "EIDW", out), -1);
    T_EQ_INT(parse("EIDW 231230ZZ\n", "EIDW", out), -1);
    T_EQ_INT(parse("<b>EIDW 231230Z</b>\n", "EIDW", out), -1);
    T_EQ_INT(parse("EIDW not found\n", "EIDW", out), -1);
    T_EQ_STR(out, "");
}

static void test_url(void)
{
    T_CASE("metar: the source's url");
    T_ASSERT(metar_url_problem(METAR_URL_DEFAULT) == NULL);
    T_ASSERT(metar_url_problem("https://aviationweather.gov/api/data/metar?ids={station}") == NULL);
    T_ASSERT(metar_url_problem("http://127.0.0.1:8080/{station}") == NULL);
    T_ASSERT(metar_url_problem("") != NULL);
    T_ASSERT(metar_url_problem("ftp://weather.test/{station}") != NULL);
    T_ASSERT(metar_url_problem("file:///etc/{station}") != NULL);
    T_ASSERT(metar_url_problem("--config") != NULL);
    T_ASSERT(metar_url_problem("https://weather.test/EIDW") != NULL);
    T_ASSERT(metar_url_problem("https://weather.test/{station}/{station}") != NULL);
    T_ASSERT(metar_url_problem("https://{station}.weather.test/") != NULL);
    T_ASSERT(metar_url_problem("https:///{station}") != NULL);
    T_ASSERT(metar_url_problem("https://user:secret@weather.test/{station}") != NULL);
    T_ASSERT(metar_url_problem("https://weather.test/{station}?by=a@b") == NULL);
    T_ASSERT(metar_url_problem("https://weather.test/{station} --output x") != NULL);
    T_ASSERT(metar_url_problem("https://weather.test/\"{station}") != NULL);
    T_ASSERT(metar_url_problem("https://weather.test/{station}\n") != NULL);
    {
        char big[600];
        memset(big, 'a', sizeof big);
        memcpy(big, "https://w/{station}", 19);
        big[sizeof big - 1] = '\0';
        T_ASSERT(metar_url_problem(big) != NULL);
    }
}

/* ---- the service on the fake curl ----------------------------------------------------- */

static void test_answers(void)
{
    loop *l = loop_new();
    metar *m;
    const char *t;
    char want[METAR_TEXT_MAX + 1u];
    metar_stats st;
    int i;
    fake_now = 1000;
    m = start(l, 10);
    T_CASE("metar: a report");
    T_EQ_STR(ask(l, m, "EIDW"), EIDW_REPORT);
    T_EQ_STR(ask(l, m, "eidw"), EIDW_REPORT);
    T_EQ_INT(started(m), 1);

    T_CASE("metar: what curl is given");
    t = ask(l, m, "args");
    T_EQ_STR(t, "ARGS 231230Z -q -sf --globoff --proto =https --connect-timeout 5 --max-time 10 --max-filesize 16384 "
                "--user-agent openfsd --write-out \\n%{http_code} %{redirect_url} --url https //weather.test/stations/ARGS.TXT");

    T_CASE("metar: an answer with control characters, colons and more lines");
    T_EQ_STR(ask(l, m, "CTRL"), "CTRL 231230Z 28012KT 9999 [31m RMK A B C");

    T_CASE("metar: a line that is too long is cut at a word");
    t = ask(l, m, "WIDE");
    snprintf(want, sizeof want, "WIDE 231230Z");
    for (i = 0; strlen(want) + 7u <= METAR_TEXT_MAX; i++) /* " WORD10" and the like */
        snprintf(want + strlen(want), sizeof want - strlen(want), " WORD%d", i);
    T_EQ_STR(t, want);

    T_CASE("metar: no such station");
    T_EQ_STR(ask(l, m, "ZZZZ"), "");
    T_EQ_STR(ask(l, m, "NONE"), "");
    T_EQ_STR(ask(l, m, "SLSH"), "");
    T_EQ_STR(ask(l, m, "SLS2"), "");
    T_EQ_STR(ask(l, m, "SLS3"), "");
    metar_get_stats(m, &st);
    T_EQ_INT((long long)st.unknown, 5);
    T_EQ_INT((long long)st.failed, 0);
    T_EQ_STR(ask(l, m, "MOVD"), "");
    metar_get_stats(m, &st);
    T_EQ_INT((long long)st.failed, 1);

    T_CASE("metar: garbage, an endless answer, a refused station, a crash: only that station has no weather");
    T_EQ_STR(ask(l, m, "HTML"), "");
    T_EQ_STR(ask(l, m, "LONG"), "");
    T_EQ_STR(ask(l, m, "ODD1"), "");
    T_EQ_STR(ask(l, m, "ODD2"), "");
    T_EQ_STR(ask(l, m, "CRSH"), "");
    metar_get_stats(m, &st);
    T_EQ_INT((long long)st.failed, 6);
    T_EQ_INT(st.up, 1);
    T_EQ_STR(ask(l, m, "KJFK"), "KJFK 231230Z 00000KT");
    no_children();
    metar_free(m);

    T_CASE("metar: if the system gives no thread, there is no weather, and the loop does not wait for the source");
    m = start(l, 10);
    thread_start_allow(0);
    T_EQ_STR(ask(l, m, "EIDW"), "");
    T_EQ_INT(started(m), 0);
    thread_start_allow(-1);
    T_EQ_STR(ask(l, m, "EIDW"), EIDW_REPORT); /* and there is the next time */
    T_EQ_INT(started(m), 1);
    no_children();
    metar_free(m);
    loop_free(l);
}

static void test_bad_station(void)
{
    static const char *const bad[] = {"",     "E",    "EID",   "EIDWX", "EI/W", "../.", "EI W", "EIDW/../../x",
                                      "%2e.", "E?DW", "EI\nW", "\xc3\xa9XY", "{st}", "EID\x01"};
    loop *l = loop_new();
    metar *m;
    size_t i;
    fake_now = 1000;
    m = start(l, 10);
    T_CASE("metar: a station that is not four letters or digits is never fetched");
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++)
        T_EQ_STR(ask(l, m, bad[i]), "");
    T_EQ_INT(started(m), 0);
    metar_free(m);
    loop_free(l);
}

static void test_cache(void)
{
    loop *l = loop_new();
    metar *m;
    got g;
    int i;
    fake_now = 1000;
    m = start(l, 10);
    T_CASE("metar: many requests at once make one fetch");
    memset(&g, 0, sizeof g);
    for (i = 0; i < 40; i++)
        metar_lookup(m, i % 2 ? "SLOW" : "slow", on_answer, &g);
    T_EQ_INT(g.answers, 0);
    wait_answers(l, &g, 40);
    T_EQ_INT(g.reports, 40);
    T_EQ_INT(started(m), 1);

    T_CASE("metar: a report is kept for five minutes");
    fake_now += METAR_REPORT_MS - 1;
    T_EQ_STR(ask(l, m, "SLOW"), "SLOW 231230Z 09003KT");
    T_EQ_INT(started(m), 1);
    fake_now += 1;
    T_EQ_STR(ask(l, m, "SLOW"), "SLOW 231230Z 09003KT");
    T_EQ_INT(started(m), 2);
#ifndef _WIN32
    T_CASE("metar: a parent that ignores SIGCHLD");
    metar_free(m);
    signal(SIGCHLD, SIG_IGN);
    m = start(l, 10);
    T_EQ_STR(ask(l, m, "EIDW"), EIDW_REPORT);
    T_EQ_STR(ask(l, m, "SLOW"), "SLOW 231230Z 09003KT");
#endif

    T_CASE("metar: an unknown station is remembered for two minutes, a failure for one");
    (void)ask(l, m, "ZZZZ");
    (void)ask(l, m, "DOWN");
    T_EQ_INT(started(m), 4);
    fake_now += METAR_FAIL_MS - 1;
    (void)ask(l, m, "ZZZZ");
    (void)ask(l, m, "DOWN");
    T_EQ_INT(started(m), 4);
    fake_now += 1;
    (void)ask(l, m, "ZZZZ");
    (void)ask(l, m, "DOWN");
    T_EQ_INT(started(m), 5);
    fake_now += METAR_UNKNOWN_MS - METAR_FAIL_MS;
    (void)ask(l, m, "ZZZZ");
    T_EQ_INT(started(m), 6);
    metar_free(m);
    loop_free(l);
}

static void test_budget(void)
{
    loop *l = loop_new();
    metar *m;
    got g;
    int i;
    char st[16];
    fake_now = 1000;
    m = start(l, 30);
    T_CASE("metar: all stations together: a burst, then one a second");
    memset(&g, 0, sizeof g);
    for (i = 0; i < METAR_BURST + 10; i++) {
        snprintf(st, sizeof st, "X%03d", i);
        metar_lookup(m, st, on_answer, &g);
    }
    T_EQ_INT(g.answers, 10); /* over the budget: answered at once */
    wait_answers(l, &g, METAR_BURST + 10);
    T_EQ_INT(g.reports, METAR_BURST);
    T_EQ_INT(started(m), METAR_BURST);
    T_EQ_STR(ask(l, m, "X000"), "X000 231230Z 00000KT"); /* still from memory */
    T_EQ_STR(ask(l, m, "Y000"), "");
    fake_now += 1000;
    T_EQ_STR(ask(l, m, "Y000"), "Y000 231230Z 00000KT"); /* being refused is not remembered */
    T_EQ_STR(ask(l, m, "Y001"), "");
    metar_free(m);
    loop_free(l);
}

static void test_failing(void)
{
    loop *l = loop_new();
    metar *m;
    buf b;
    got g;
    fake_now = 1000;
    count_lines(TE(server_metar_log_source_failing), TE(server_metar_log_source_works));
    m = start(l, 10);
    T_CASE("metar: a failing source is left alone, longer each time");
    (void)ask(l, m, "DOWN");
    (void)ask(l, m, "NDNS");
    T_EQ_INT(is_up(m), 1);
    (void)ask(l, m, "DWN2");
    T_EQ_INT(is_up(m), 0);
    T_EQ_INT(log_lines, 1);
    T_EQ_STR(ask(l, m, "EIDW"), "");
    T_EQ_INT(started(m), 3);
    fake_now += METAR_PAUSE_MS;
    memset(&g, 0, sizeof g);
    metar_lookup(m, "DWN3", on_answer, &g); /* one try */
    metar_lookup(m, "EIDW", on_answer, &g); /* not a second beside it */
    T_EQ_INT(g.answers, 1);
    wait_answers(l, &g, 2);
    T_EQ_INT(started(m), 4);
    fake_now += METAR_PAUSE_MS;
    T_EQ_STR(ask(l, m, "EIDW"), "");
    T_EQ_INT(started(m), 4);
    T_EQ_INT(log_lines, 1); /* said once */
    buf_init(&b, 8192);
    metar_metrics_cb(m, &b);
    buf_putc(&b, '\0');
    T_ASSERT(!b.err && strstr(b.p, "\nopenfsd_metar_source_up 0\n") != NULL);
    T_ASSERT(!b.err && strstr(b.p, "\nopenfsd_metar_fetches_total{result=\"failed\"} 4\n") != NULL);
    T_ASSERT(!b.err && strstr(b.p, "\nopenfsd_metar_requests_total{result=\"none\"} 7\n") != NULL);
    buf_free(&b);

    T_CASE("metar: and used again when it works");
    fake_now += METAR_PAUSE_MS;
    T_EQ_STR(ask(l, m, "EIDW"), EIDW_REPORT);
    T_EQ_INT(is_up(m), 1);
    T_EQ_INT(log_lines, 2);
    T_EQ_STR(ask(l, m, "KJFK"), "KJFK 231230Z 00000KT");

    T_CASE("metar: a source that says \"too many requests\" is left alone at once");
    (void)ask(l, m, "BUSY");
    T_EQ_INT(is_up(m), 0);
    metar_free(m);

    T_CASE("metar: a source that has never given a report, but answers");
    m = start(l, 10);
    (void)ask(l, m, "HTML");
    (void)ask(l, m, "LONG");
    (void)ask(l, m, "ODD1");
    T_EQ_INT(is_up(m), 0);
    log_set_sink(NULL, NULL);
    metar_free(m);
    loop_free(l);
}

/* What it says of its threads. */
static int threads_say(metar *m, const char *want)
{
    buf b;
    int yes;
    buf_init(&b, 8192);
    metar_metrics_cb(m, &b);
    buf_putc(&b, '\0');
    yes = !b.err && strstr(b.p, want) != NULL;
    buf_free(&b);
    return yes;
}

static void test_timeout(void)
{
    loop *l = loop_new();
    metar *m;
    long long t0;
    got g;
    fake_now = 1000;
    m = start(l, 1);
    T_CASE("metar: a source that does not answer in time");
    t0 = loop_now_ms();
    T_EQ_STR(ask(l, m, "HANG"), "");
    t0 = loop_now_ms() - t0;
    T_ASSERT(t0 >= 1000 && t0 < 10000);
    no_children();
    metar_free(m);

    T_CASE("metar: stopping while fetches run and wait answers everyone");
    m = start(l, 30);
    memset(&g, 0, sizeof g);
    metar_lookup(m, "HANG", on_answer, &g);
    metar_lookup(m, "HANG", on_answer, &g);
    for (t0 = 0; t0 < 20; t0++) { /* more than run at once */
        char st[8];
        snprintf(st, sizeof st, "H%03d", (int)t0);
        metar_lookup(m, st, on_answer, &g);
    }
    loop_run_once(l, 200);
    /* One fetch hangs: the others get threads of their own, up to four. */
    T_ASSERT(threads_say(m, "\nopenfsd_metar_threads 1\n"));
    T_ASSERT(threads_say(m, "\nopenfsd_metar_threads_max 4\n"));
    metar_threads_tick(m, 1000);
    T_EQ_INT(metar_threads_wait_ms(m, 1000, 5000), 20);
    for (t0 = 1020; t0 < 200000 && !threads_say(m, "\nopenfsd_metar_threads 4\n"); t0 += 20) {
        metar_threads_tick(m, t0);
        loop_run_once(l, 1);
    }
    T_ASSERT(threads_say(m, "\nopenfsd_metar_threads 4\n"));
    T_EQ_INT(metar_threads_wait_ms(NULL, 1, 7), 7);
    t0 = loop_now_ms();
    metar_stop(m);
    T_ASSERT(loop_now_ms() - t0 < 5000);
    T_EQ_INT(g.answers, 22);
    no_children();
    metar_threads_tick(m, 300000);
    metar_threads_rest(m);
    metar_lookup(m, "EIDW", on_answer, &g);
    T_EQ_INT(g.answers, 23);
    T_EQ_STR(g.text, "");
    metar_free(m);
    loop_free(l);
}

static void test_off(void)
{
    loop *l = loop_new();
    metar_config c;
    metar *m;
    buf b;
    fake_now = 1000;
    memset(&c, 0, sizeof c);
    c.url = "off";
    c.now_ms = fake_clock;
    m = metar_new(l, &c);
    T_CASE("metar: off");
    T_EQ_STR(ask(l, m, "EIDW"), "");
    T_EQ_INT(started(m), 0);
    buf_init(&b, 8192);
    metar_metrics_cb(m, &b);
    T_EQ_INT((long long)b.len, 0);
    buf_free(&b);
    metar_free(m);

    T_CASE("metar: a bad url is refused");
    c.url = "https://weather.test/";
    T_ASSERT(metar_new(l, &c) == NULL);

    T_CASE("metar: a curl that cannot be started");
    c.url = FAKE_URL;
    c.curl = "/no/such/curl";
    m = metar_new(l, &c);
    T_EQ_STR(ask(l, m, "EIDW"), "");
    metar_free(m);
#ifndef _WIN32
    {
        const char *p = getenv("PATH");
        char old[8192], path[1024];
        T_CASE("metar: curl is not installed: said once, and no weather");
        snprintf(old, sizeof old, "%s", p ? p : "");
        T_EQ_INT(child_find("sh", path, sizeof path), 0);
        T_EQ_INT(path[0], '/');
        T_EQ_INT(child_find("no-such-program", path, sizeof path), -1);
        T_EQ_INT(setenv("PATH", "/no/such/dir:.:", 1), 0);
        c.curl = NULL;
        count_lines(TE(server_metar_log_no_curl), TE(server_metar_log_no_curl));
        m = metar_new(l, &c);
        T_ASSERT(m != NULL);
        T_EQ_STR(ask(l, m, "EIDW"), "");
        T_EQ_STR(ask(l, m, "EGLL"), "");
        T_EQ_INT(log_lines, 1);
        T_EQ_INT(is_up(m), 0);
        log_set_sink(NULL, NULL);
        T_EQ_INT(setenv("PATH", old, 1), 0);
        metar_free(m);
    }
#endif
    loop_free(l);
}

#ifndef _WIN32
static void test_leaks(void)
{
    loop *l = loop_new();
    metar *m;
    sock_t s;
    store *db = store_open(":memory:");
    int fd, port = 0;
    fake_now = 1000;
    T_CASE("metar: the child gets none of the server's descriptors");
    fd = open("/dev/null", O_RDONLY); /* like fopen: not close-on-exec */
    s = sock_listen("127.0.0.1:0", 4, &port);
    T_ASSERT(fd > 2 && s != SOCK_INVALID && db != NULL);
    T_ASSERT((fcntl(fd, F_GETFD) & FD_CLOEXEC) == 0);
    T_EQ_INT(dup2(fd, HIGH_FD), HIGH_FD);
    T_EQ_INT(dup2(s, HIGH_FD + 1), HIGH_FD + 1);
    m = start(l, 10);
    T_EQ_STR(ask(l, m, "FDSS"), "FDSS 231230Z 0 LOW 0 HIGH");
    close(HIGH_FD);
    close(HIGH_FD + 1);

    T_CASE("metar: nor its environment, which may hold passwords");
    T_EQ_INT(setenv("OPENFSD_METRICS_TOKEN", "secret", 1), 0);
    T_EQ_INT(setenv("NOTIFY_SOCKET", "/run/x", 1), 0);
    T_EQ_INT(setenv("no_proxy", "example", 1), 0);
    {
        const char *t = ask(l, m, "ENVS");
        T_ASSERT(strncmp(t, "ENVS 231230Z", 12) == 0);
        T_ASSERT(strstr(t, "no_proxy=example") != NULL);
        T_ASSERT(strstr(t, "OPENFSD") == NULL && strstr(t, "NOTIFY") == NULL && strstr(t, "PATH=") == NULL);
    }
    unsetenv("OPENFSD_METRICS_TOKEN");
    unsetenv("NOTIFY_SOCKET");
    unsetenv("no_proxy");
    metar_free(m);
    close(fd);
    sock_close(s);
    store_close(db);
    loop_free(l);
}
#endif

/* ---- both protocols -------------------------------------------------------------------- */

typedef struct {
    env e;
    v2srv *v;
    v2c *c;
    int reports, errors, code;
    char station[16], text[METAR_TEXT_MAX + 1u];
} both;

static void on_cev(void *ud, v2c *c, const v2c_event *ev)
{
    both *f = ud;
    (void)c;
    if (ev->type != V2C_EV_MESSAGE)
        return;
    if (ev->msg->type == V2_MSG_METAR) {
        slice t = ev->msg->u.metar.text, s = ev->msg->u.metar.station;
        f->reports++;
        snprintf(f->text, sizeof f->text, "%.*s", (int)t.n, t.p);
        snprintf(f->station, sizeof f->station, "%.*s", (int)s.n, s.p);
    } else if (ev->msg->type == V2_MSG_ERROR && ev->msg->u.error.ref_type == V2_MSG_METAR_REQUEST) {
        f->errors++;
        f->code = ev->msg->u.error.code;
    }
}

static void both_pump(both *f, int rounds)
{
    while (rounds-- > 0) {
        int wait = v2srv_timeout_ms(f->v, 5);
        if (f->c)
            wait = v2c_timeout_ms(f->c, wait);
        loop_run_once(f->e.l, wait);
        v2srv_service(f->v);
        if (f->c)
            v2c_service(f->c);
        fsd_server_flush(f->e.srv);
    }
}

static int both_line(both *f, tclient *c, const char *want)
{
    long long until = loop_now_ms() + 15000;
    size_t n = strlen(want), i;
    while (loop_now_ms() < until) {
        tc_drain(c);
        for (i = 0; i + n <= c->n; i++)
            if (memcmp(c->in + i, want, n) == 0) {
                c->n = 0;
                return 1;
            }
        both_pump(f, 1);
    }
    return 0;
}

static void ask_v2(both *f, const char *station)
{
    v2_msg q;
    v2_msg_init(&q, V2_MSG_METAR_REQUEST);
    q.u.metar_request.station = slice_cstr(station);
    T_EQ_INT(v2c_send(f->c, &q), 0);
}

static void both_wait(both *f, const int *what, int n)
{
    long long until = loop_now_ms() + 15000;
    while (*what < n && loop_now_ms() < until)
        both_pump(f, 1);
    T_EQ_INT(*what, n);
}

static void both_login(both *f)
{
    v2c_config cc;
    long long until = loop_now_ms() + 15000;
    v2c_config_defaults(&cc);
    T_EQ_INT(v2c_config_link(&cc, v2srv_join_link(f->v)), 0);
    cc.cid = 1000;
    cc.secret = "pw";
    cc.label = "V2P";
    cc.on_event = on_cev;
    cc.ud = f;
    f->c = v2c_new(&cc, tp_driver_now());
    T_ASSERT(f->c != NULL);
    T_EQ_INT(v2c_attach(f->c, f->e.l), 0);
    T_EQ_INT(v2c_start(f->c, tp_driver_now()), 0);
    while (!v2c_online(f->c) && loop_now_ms() < until)
        both_pump(f, 1);
    T_ASSERT(v2c_online(f->c));
}

static void test_protocols(void)
{
    static both f;
    fsd_config fc;
    v2srv_config vc;
    uint8_t priv[32];
    tclient p, p2;
    metar_config mc;
    metar *m;
    long long t0;
    memset(&f, 0, sizeof f);
    T_CASE("metar: plaintext FSD and v2, end to end");
    fake_now = 1000;
    memset(&mc, 0, sizeof mc);
    mc.url = FAKE_URL;
    mc.curl = self();
    mc.timeout_s = 30;
    mc.now_ms = fake_clock;
    env_config(&fc);
    f.e.l = loop_new();
    f.e.w = workers_start(f.e.l, 2);
    m = metar_new(f.e.l, &mc);
    T_ASSERT(f.e.w != NULL && m != NULL);
    fc.metar = metar_lookup;
    fc.metar_ctx = m;
    f.e.srv = fsd_server_start(&fc, f.e.l, f.e.w, &f.e.port);
    v2srv_config_defaults(&vc);
    memset(priv, 5, sizeof priv);
    noise_keypair_from_private(&vc.key, priv);
    vc.listen = "127.0.0.1:0";
    vc.auth = fc.auth;
    vc.build_threads = 1;
    vc.metar = metar_lookup;
    vc.metar_ctx = m;
    f.v = v2srv_start(&vc, f.e.l, f.e.w, f.e.srv);
    T_ASSERT(f.e.srv != NULL && f.v != NULL);
    login_pilot(&f.e, &p, "FSD1", 1000, 101);
    T_ASSERT(both_line(&f, &p, "#TMserver:FSD1:"));
    both_login(&f);

    tc_send(&f.e, &p, "$AXFSD1:SERVER:METAR:EIDW");
    T_ASSERT(both_line(&f, &p, "$ARserver:FSD1:METAR:" EIDW_REPORT "\r\n"));
    ask_v2(&f, "EIDW");
    both_wait(&f, &f.reports, 1);
    T_EQ_STR(f.text, EIDW_REPORT);
    T_EQ_STR(f.station, "EIDW");
    T_EQ_INT(started(m), 1); /* one report for both protocols */
    ask_v2(&f, "ctrl");
    both_wait(&f, &f.reports, 2);
    T_EQ_STR(f.text, "CTRL 231230Z 28012KT 9999 [31m RMK A B C");
    tc_send(&f.e, &p, "$AXFSD1:SERVER:METAR:CTRL");
    T_ASSERT(both_line(&f, &p, "$ARserver:FSD1:METAR:CTRL 231230Z 28012KT 9999 [31m RMK A B C\r\n"));

    T_CASE("metar: no report, both protocols");
    tc_send(&f.e, &p, "$AXFSD1:SERVER:METAR:ZZZZ");
    T_ASSERT(both_line(&f, &p, "$ERserver:FSD1:009:ZZZZ:"));
    ask_v2(&f, "ZZZZ");
    both_wait(&f, &f.errors, 1);
    T_EQ_INT(f.code, V2_EC_NO_WEATHER);
    ask_v2(&f, "EIDWX");
    both_wait(&f, &f.errors, 2);
    tc_send(&f.e, &p, "$AXFSD1:SERVER:METAR:DUB");
    T_ASSERT(both_line(&f, &p, "$ERserver:FSD1:009:DUB:"));
    T_EQ_INT(started(m), 3);

    T_CASE("metar: clients that leave while their request runs");
    login_pilot(&f.e, &p2, "FSD2", 1000, 101);
    T_ASSERT(both_line(&f, &p2, "#TMserver:FSD2:"));
    tc_send(&f.e, &p2, "$AXFSD2:SERVER:METAR:SLOW");
    ask_v2(&f, "SLOW");
    both_pump(&f, 5);
    T_EQ_INT(started(m), 4);
    tc_close(&p2);
    v2c_stop(f.c, tp_driver_now());
    both_pump(&f, 5);
    v2c_free(f.c);
    f.c = NULL;
    tc_send(&f.e, &p, "$AXFSD1:SERVER:METAR:SLOW");
    T_ASSERT(both_line(&f, &p, "$ARserver:FSD1:METAR:SLOW 231230Z 09003KT\r\n"));
    T_EQ_INT(started(m), 4);

    T_CASE("metar: the server stops while requests run");
    f.reports = f.errors = 0;
    both_login(&f);
    tc_send(&f.e, &p, "$AXFSD1:SERVER:METAR:HANG");
    ask_v2(&f, "HANG");
    both_pump(&f, 10);
    T_EQ_INT(started(m), 5);
    t0 = loop_now_ms();
    metar_stop(m); /* the order main.c stops things in */
    workers_stop(f.e.w);
    v2srv_stop(f.v);
    fsd_server_stop(f.e.srv);
    metar_free(m);
    T_ASSERT(loop_now_ms() - t0 < 10000);
    no_children();
    v2c_free(f.c);
    tc_close(&p);
    loop_free(f.e.l);
}

/* ---- the installed curl on a server here ------------------------------------------------ */

typedef struct {
    int requests, bad_agent;
    http_req *held;
} source;

static void serve(void *ctx, http_req *r)
{
    source *s = ctx;
    slice p = http_path(r), ua = http_header(r, "User-Agent");
    static char big[METAR_BODY_MAX * 2];
    s->requests++;
    s->bad_agent += !slice_eq_cstr(ua, "openfsd") || http_header(r, "Referer").n || http_header(r, "Cookie").n;
    if (slice_eq_cstr(p, "/m/EIDW")) {
        http_respond(r, 200, "text/plain", NULL, "2026/12/23 12:30\n" EIDW_REPORT "\n", 18 + strlen(EIDW_REPORT));
    } else if (slice_eq_cstr(p, "/m/MOVD")) {
        http_respond(r, 302, "text/plain", "Location: /m/EIDW\r\n", "", 0);
    } else if (slice_eq_cstr(p, "/m/SLSH")) {
        http_respond(r, 301, "text/plain", "Location: /m/SLSH/\r\n", "moved\n", 6);
    } else if (slice_eq_cstr(p, "/m/BIGG")) {
        memset(big, 'A', sizeof big);
        http_respond(r, 200, "text/plain", NULL, big, sizeof big);
    } else if (slice_eq_cstr(p, "/m/EMTY")) {
        http_respond(r, 200, "text/plain", NULL, "", 0);
    } else if (slice_eq_cstr(p, "/m/SLOW")) {
        s->held = r; /* never answered in time */
    } else {
        http_respond(r, 404, "text/plain", NULL, "no such station\n", 16);
    }
}

static void test_real_curl(void)
{
    loop *l = loop_new();
    http_config hc;
    http_server *h;
    metar_config c;
    metar *m;
    metar_stats st;
    source src;
    char path[1024], url[128];
    int port = 0;
    T_CASE("metar: the installed curl against a server here");
    if (child_find("curl", path, sizeof path) != 0) {
        fprintf(stderr, "metar: curl is not installed: its cases are skipped\n");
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
    snprintf(url, sizeof url, "http://127.0.0.1:%d/m/{station}", port);
    memset(&c, 0, sizeof c);
    c.url = url;
    c.timeout_s = 2;
    c.now_ms = fake_clock;
    fake_now = 1000;
    m = metar_new(l, &c);
    T_ASSERT(m != NULL);
    T_EQ_STR(ask(l, m, "EIDW"), EIDW_REPORT);
    T_EQ_STR(ask(l, m, "EIDW"), EIDW_REPORT);
    T_EQ_INT(src.requests, 1);
    T_EQ_STR(ask(l, m, "ZZZZ"), "");
    T_EQ_STR(ask(l, m, "EMTY"), "");
    T_EQ_STR(ask(l, m, "SLSH"), "");
    metar_get_stats(m, &st);
    T_EQ_INT((long long)st.unknown, 3);
    T_EQ_STR(ask(l, m, "MOVD"), ""); /* redirects are not followed */
    T_EQ_INT(src.requests, 5);
    T_EQ_STR(ask(l, m, "BIGG"), "");
    metar_get_stats(m, &st);
    T_EQ_INT((long long)st.failed, 2);
    T_EQ_INT(st.up, 1);
    fake_now += METAR_REPORT_MS;
    T_EQ_STR(ask(l, m, "EIDW"), EIDW_REPORT);
    T_EQ_INT(src.requests, 7);
    T_EQ_STR(ask(l, m, "SLOW"), "");
    metar_get_stats(m, &st);
    T_EQ_INT((long long)st.failed, 3);
    T_EQ_INT(src.bad_agent, 0);
    if (src.held)
        http_respond(src.held, 404, "text/plain", NULL, "", 0);
    http_stop(h);
    /* nobody listens there any more */
    T_EQ_STR(ask(l, m, "EGLL"), "");
    metar_get_stats(m, &st);
    T_EQ_INT((long long)st.failed, 4);
    no_children();
    metar_free(m);
    loop_free(l);
}

void suite_metar(void)
{
    log_set_level(LOG_ERROR);
    test_parse();
    test_url();
    test_bad_station();
    test_answers();
    test_cache();
    test_budget();
    test_timeout();
#ifndef _WIN32
    test_leaks();
#endif
    test_protocols();
    test_real_curl();
    log_set_level(LOG_INFO); /* these two count log lines */
    test_failing();
    test_off();
}

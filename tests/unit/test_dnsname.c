/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The name that follows the server (src/app/dnsname.c). The program is this very one, which main() turns into dnsname_fake. What it does and
 * where it notes how it was called stands in files whose name it gets in the one variable that is passed on for a setting. */
#include "app/dnsname.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "crypto/crypto.h"
#include "handoff/handoff.h"
#include "harness.h"
#include "net/child.h"
#include "net/workers.h"
#include "suites.h"
#include "text/server.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#define FILES_VAR "OPENFSD_ROUTE53_ZONE"
#define NAME "fsd.example.org"

static char files[600]; /* and ".does", ".calls" behind it */

static FILE *open_file(const char *what, const char *mode)
{
    char path[640];
    snprintf(path, sizeof path, "%s.%s", files, what);
    return fopen(path, mode);
}

static void note(const char *line)
{
    FILE *f = open_file("calls", "ab");
    if (f != NULL) {
        fprintf(f, "%s\n", line);
        (void)fclose(f);
    }
}

/* ---- the program ------------------------------------------------------------------------ */

/* .does: a line for each of the two calls: its exit code, a space, what it prints ('|' ends a line). */
int dnsname_fake(int argc, char **argv)
{
    char does[2][300] = {"", ""}, all[400] = "", *p;
    const char *v = getenv(FILES_VAR);
    int point = strcmp(argv[1], "point") == 0, i;
    FILE *f;
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (v == NULL || getenv("OPENFSD_DNS_TEST_SECRET") != NULL)
        return 99;
    snprintf(files, sizeof files, "%s", v);
    if (strcmp(argv[1], "late") == 0) { /* started by the program: it must not live longer */
        note("began");
        thread_sleep_ms(1500);
        note("late");
        return 0;
    }
    for (i = 1; i < argc; i++) {
        size_t n = strlen(all);
        snprintf(all + n, sizeof all - n, "%s%s", i > 1 ? " " : "", argv[i]);
    }
    note(all);
    f = open_file("does", "rb");
    if (f == NULL || fgets(does[0], sizeof does[0], f) == NULL || fgets(does[1], sizeof does[1], f) == NULL)
        return 98;
    (void)fclose(f);
    p = does[point];
    p[strcspn(p, "\n")] = '\0';
    if (strcmp(p, "crash") == 0) {
        thread_sleep_ms(20);
        abort();
    }
    if (strcmp(p, "flood") == 0) {
        for (i = 0; i < 100000; i++)
            puts("198.51.100.1");
        return 0;
    }
    if (strcmp(p, "starts") == 0) {
        static const char *const env[] = {FILES_VAR, NULL};
        const char *av[3];
        child_spec c;
        buf out;
        av[0] = argv[0];
        av[1] = "late";
        av[2] = NULL;
        memset(&c, 0, sizeof c);
        c.argv = av;
        c.env = env;
        c.timeout_ms = 30000;
        buf_init(&out, 100);
        (void)child_run(&c, &out);
        note("ended");
        return 0;
    }
    for (i = 2; p[0] != '\0' && p[1] != '\0' && p[i] != '\0'; i++)
        putchar(p[i] == '|' ? '\n' : p[i]);
    return p[0] - '0';
}

/* ---- pure ------------------------------------------------------------------------------- */

static void test_names(void)
{
    static const char *const good[] = {"fsd.example.org", "a.b", "box", "FSD.Example.ORG", "1.example.org", "x_y.example.org", "3com", "a-b.c-d"};
    static const char *const bad[] = {"", ".", "a.", ".a", "a..b", "-a.b", "a-.b", "a.b-", "a.-b", "1.2.3.4", "1.2.3", "2001:db8::1", "[::1]", "a b",
                                      "a.b:6810", "a/b", "a;b", "a.b\n", "caf\xc3\xa9.fr", "--help", "a.1"};
    char longest[300];
    size_t i;
    T_CASE("which texts are names");
    for (i = 0; i < sizeof good / sizeof good[0]; i++)
        if (!dnsname_is_name(good[i]))
            t_fail(__FILE__, __LINE__, "\"%s\" is a name", good[i]);
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++)
        if (dnsname_is_name(bad[i]))
            t_fail(__FILE__, __LINE__, "\"%s\" is no name", bad[i]);
    for (i = 0; i < 253; i++)
        longest[i] = i % 64 == 63 ? '.' : 'a';
    longest[253] = '\0';
    T_ASSERT(dnsname_is_name(longest));
    longest[63] = 'a';
    T_ASSERT(!dnsname_is_name(longest)); /* a part of more than 63 */
    longest[63] = '.';
    longest[253] = 'a';
    longest[254] = '\0';
    T_ASSERT(!dnsname_is_name(longest));
}

static void test_program(void)
{
    char out[64];
    T_CASE("which program --dns means");
#ifdef _WIN32
    T_EQ_INT(dnsname_program("C:\\dns\\point.exe", NULL, out, sizeof out), 0);
    T_EQ_STR(out, "C:\\dns\\point.exe");
    T_EQ_INT(dnsname_program("/usr/bin/point", NULL, out, sizeof out), -1);
#else
    T_EQ_INT(dnsname_program("/usr/bin/point", NULL, out, sizeof out), 0);
    T_EQ_STR(out, "/usr/bin/point");
#endif
    T_EQ_INT(dnsname_program("route53", NULL, out, sizeof out), 0);
    T_EQ_STR(out, "/usr/local/share/openfsd/dns-route53");
    T_EQ_INT(dnsname_program("route53", "/no/such/place", out, sizeof out), 0);
    T_EQ_STR(out, "/usr/local/share/openfsd/dns-route53");
    T_EQ_INT(dnsname_program("route54", NULL, out, sizeof out), -1);
    T_EQ_INT(dnsname_program("dns/point", NULL, out, sizeof out), -1);
    T_EQ_INT(dnsname_program("./point", NULL, out, sizeof out), -1);
    T_EQ_INT(dnsname_program("", NULL, out, sizeof out), -1);
    T_EQ_INT(dnsname_program("route53", NULL, out, 10), -1);
}

/* What it makes of an output: "?" if nothing. */
static const char *parsed(const char *printed)
{
    static char out[DNSNAME_TEXT_MAX];
    dnsname_addrs a;
    if (dnsname_parse(slice_cstr(printed), &a) != 0)
        return "?";
    dnsname_text(&a, out);
    return out;
}

static void test_parse(void)
{
    static const char *const bad[] = {"fsd.example.org\n", "203.0.113.7 203.0.113.8\n", "203.0.113.7:6810\n", "203.0.113\n", "203.0.113.256\n",
                                      "0.0.0.0\n", "::\n", "224.0.0.1\n", "255.255.255.255\n", "ff02::1\n", "fe80::1\n", "[2001:db8::7]\n",
                                      "2001:db8::7%eth0\n", "203.0.113.7\n<html>\n", "address: 203.0.113.7\n", "0x7f.1\n",
                                      "2001:db8:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0:0\n"};
    dnsname_addrs a, b;
    char text[DNSNAME_TEXT_MAX];
    size_t i;
    T_CASE("what `addresses` prints");
    T_EQ_STR(parsed("203.0.113.7\n"), "203.0.113.7");
    T_EQ_STR(parsed("203.0.113.7"), "203.0.113.7");
    T_EQ_STR(parsed("\r\n  203.0.113.7\t\r\n\n"), "203.0.113.7");
    T_EQ_STR(parsed("2001:db8::7\n203.0.113.7\n"), "203.0.113.7, 2001:db8::7");
    T_EQ_STR(parsed("2001:db8::7\n"), "2001:db8::7");
    T_EQ_STR(parsed("::ffff:203.0.113.7\n"), "203.0.113.7");
    T_EQ_STR(parsed("203.0.113.7\n203.0.113.8\n2001:db8::7\n2001:db8::8\n"), "203.0.113.7, 2001:db8::7"); /* the first of each */
    T_EQ_STR(parsed("10.0.0.7\n"), "10.0.0.7"); /* a server for a network of one's own */
    T_EQ_STR(parsed(""), "");
    T_EQ_STR(parsed("\n\n"), "");
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++)
        if (strcmp(parsed(bad[i]), "?") != 0)
            t_fail(__FILE__, __LINE__, "taken for addresses: %s", bad[i]);
    T_EQ_INT(dnsname_parse(slice_make("203.0.113.7\0x\n", 14), &a), -1);

    T_CASE("addresses with a port, and whether they are the same");
    T_EQ_INT(dnsname_parse(slice_cstr("2001:db8::7\n203.0.113.7\n"), &a), 0);
    dnsname_places(&a, 6810, text);
    T_EQ_STR(text, "203.0.113.7:6810,[2001:db8::7]:6810");
    T_ASSERT(handoff_address_ok(text));
    T_EQ_INT(dnsname_parse(slice_cstr("ffff:ffff:ffff:ffff:ffff:ffff:ffff:fffe\n"), &b), -1);
    T_EQ_INT(dnsname_parse(slice_cstr("2001:ffff:ffff:ffff:ffff:ffff:ffff:fffe\n255.0.0.1\n"), &b), -1);
    T_EQ_INT(dnsname_parse(slice_cstr("2001:ffff:ffff:ffff:ffff:ffff:ffff:fffe\n223.255.255.254\n"), &b), 0);
    dnsname_places(&b, 65535, text);
    T_EQ_STR(text, "223.255.255.254:65535,[2001:ffff:ffff:ffff:ffff:ffff:ffff:fffe]:65535"); /* the longest */
    T_ASSERT(handoff_address_ok(text));
    T_ASSERT(dnsname_same(&a, &a) && !dnsname_same(&a, &b));
    T_EQ_INT(dnsname_parse(slice_cstr("203.0.113.7\n"), &b), 0);
    T_ASSERT(!dnsname_same(&a, &b));

    T_CASE("where the server listens");
    T_EQ_INT(dnsname_kind(""), 0);
    T_EQ_INT(dnsname_kind("::"), 0);
    T_EQ_INT(dnsname_kind("fsd.example.org"), 0);
    T_EQ_INT(dnsname_kind("0.0.0.0"), 4);
    T_EQ_INT(dnsname_kind("10.0.0.7"), 4);
    T_EQ_INT(dnsname_kind("2001:db8::7"), 6);
}

/* ---- with the program ------------------------------------------------------------------- */

static const char *self(void)
{
#ifdef _WIN32
    static char path[1024];
    if (GetModuleFileNameA(NULL, path, sizeof path) > 0)
        return path;
#endif
    return t_program;
}

static void set_var(const char *name, const char *value)
{
#ifdef _WIN32
    char both[700];
    snprintf(both, sizeof both, "%s=%s", name, value);
    (void)_putenv(both);
#else
    if (value[0])
        (void)setenv(name, value, 1);
    else
        (void)unsetenv(name);
#endif
}

static void does(const char *addresses, const char *point)
{
    FILE *f = open_file("does", "wb");
    T_ASSERT(f != NULL);
    if (f != NULL) {
        fprintf(f, "%s\n%s\n", addresses, point);
        (void)fclose(f);
    }
}

/* How it was called since the last time, with '|' behind each. */
static const char *calls(void)
{
    static char got[2000];
    static long seen; /* the file only grows: the program may be writing to it now */
    FILE *f = open_file("calls", "rb");
    size_t n = 0, i;
    if (f != NULL) {
        if (fseek(f, seen, SEEK_SET) == 0)
            n = fread(got, 1, sizeof got - 1u, f);
        (void)fclose(f);
        seen += (long)n;
    }
    got[n] = '\0';
    for (i = 0; i < n; i++)
        if (got[i] == '\n')
            got[i] = '|';
    return got;
}

static int never(void *ud)
{
    (void)ud;
    return 0;
}

static int at_once(void *ud)
{
    (void)ud;
    return 1;
}

/* The addresses, or the reason. */
static int kind; /* of addresses */

static const char *asked(const char *program, const char *addresses, int (*stop)(void *))
{
    static char out[DNSNAME_WHY_MAX];
    char why[DNSNAME_WHY_MAX];
    dnsname_addrs a;
    does(addresses, "0 ");
    if (dnsname_ask(program, kind, stop, NULL, &a, why) != 0)
        snprintf(out, sizeof out, "%s", why);
    else
        dnsname_text(&a, out);
    return out;
}

static void test_ask(void)
{
    char want[DNSNAME_WHY_MAX];
    const char *got;
    T_CASE("the program is asked for addresses");
    got = asked(self(), "0 203.0.113.7|2001:db8::7|", never);
    T_EQ_STR(got, "203.0.113.7, 2001:db8::7");
    got = calls(); /* T_EQ_STR looks twice */
    T_EQ_STR(got, "addresses|");
    T_CASE("the server listens on one kind only");
    kind = 4;
    T_EQ_STR(asked(self(), "0 203.0.113.7|2001:db8::7|", never), "203.0.113.7");
    T_EQ_STR(asked(self(), "0 2001:db8::7|", never), TE(server_dns_log_why_no_address));
    kind = 6;
    T_EQ_STR(asked(self(), "0 203.0.113.7|2001:db8::7|", never), "2001:db8::7");
    kind = 0;
    T_CASE("and does not get the server's environment");
#ifndef _WIN32
    set_var("OPENFSD_DNS_TEST_SECRET", "x");
    T_EQ_STR(asked(self(), "0 203.0.113.7|", never), "203.0.113.7");
    set_var("OPENFSD_DNS_TEST_SECRET", "");
#endif
    T_CASE("why it did not work");
    T_EQ_STR(asked(self(), "3 one|the zone is locked\x1b[1m||", never), "the zone is locked [1m");
    snprintf(want, sizeof want, TE(server_dns_log_why_exit_code), 3);
    T_EQ_STR(asked(self(), "3 ", never), want);
    T_EQ_STR(asked(self(), "0 nonsense|", never), TE(server_dns_log_why_bad_line));
    T_EQ_STR(asked(self(), "0 ", never), TE(server_dns_log_why_no_address));
    T_EQ_STR(asked(self(), "flood", never), TE(server_dns_log_why_too_long));
#ifndef _WIN32 /* a crash there may open a window */
    T_EQ_STR(asked(self(), "crash", never), TE(server_dns_log_why_crashed));
    snprintf(want, sizeof want, TE(server_dns_log_why_not_started), "/no/such/program");
    T_EQ_STR(asked("/no/such/program", "0 ", never), want);
#endif
    T_EQ_STR(asked(self(), "starts", at_once), TE(server_dns_log_why_stopping));
}

static long long clock_ms;
static long long fake_clock(void) { return clock_ms; }

typedef struct {
    loop *l;
    dnsname *d;
    int may;
    uint32_t silent;
} world_;

/* The program runs if it is time for it, and ends. How it was called. */
static void expect(world_ *w, const char *want, int line)
{
    const char *got;
    long long until = loop_now_ms() + 20000;
    dnsname_tick(w->d, clock_ms, w->may, w->silent);
    while (dnsname_running(w->d) && loop_now_ms() < until) {
        loop_run_once(w->l, 10);
        dnsname_tick(w->d, clock_ms, w->may, w->silent);
    }
    got = calls();
    t_checks++;
    if (strcmp(got, want) != 0)
        t_fail(__FILE__, line, "the program was called \"%s\", want \"%s\"", got, want);
}
#define EXPECT(want) expect(&w, want, __LINE__)
#define ADDR "addresses|"
#define POINT(to) "point " NAME " 6810 30 " to "|"
#define LONG 1000000000

static world_ keeper(void)
{
    world_ w;
    dnsname_config c;
    memset(&w, 0, sizeof w);
    memset(&c, 0, sizeof c);
    c.program = self();
    c.name = NAME;
    c.port = 6810;
    c.ttl_s = DNSNAME_TTL_S;
    c.now_ms = fake_clock;
    w.l = loop_new();
    w.d = dnsname_new(w.l, &c);
    w.may = 1;
    T_ASSERT(w.l != NULL && w.d != NULL);
    return w;
}

/* Nothing is due, once its thread has gone. */
static void wait_long(world_ *w)
{
    long long until = loop_now_ms() + 5000;
    while (dnsname_wait_ms(w->d, clock_ms, LONG) != LONG && loop_now_ms() < until)
        loop_run_once(w->l, 5);
    T_EQ_INT(dnsname_wait_ms(w->d, clock_ms, LONG), LONG);
}

static void end(world_ *w)
{
    dnsname_stop(w->d);
    dnsname_free(w->d);
    loop_free(w->l);
}

static void test_keeper(void)
{
    static const int pauses[] = {5, 10, 20, 40, 80, 160, 300, 300};
    world_ w = keeper();
    size_t i;
    clock_ms = 1000000;
    T_CASE("not while another one is the server");
    does("0 203.0.113.7|", "0 ");
    w.may = 0;
    T_EQ_INT(dnsname_wait_ms(w.d, clock_ms, LONG), 0); /* nobody has said yet whether it may */
    EXPECT("");
    T_EQ_INT(dnsname_wait_ms(w.d, clock_ms, LONG), LONG);

    T_CASE("at the start, once");
    w.may = 1;
    EXPECT(ADDR POINT("203.0.113.7"));
    dnsname_threads_rest(w.d);
    clock_ms += 3600000;
    EXPECT("");
    wait_long(&w); /* an empty server sleeps */

    T_CASE("clients fell silent, and the address is the same");
    w.silent = 1;
    EXPECT(ADDR);
    T_CASE("not again within 30 s, and then once for all of them");
    w.silent = 2;
    EXPECT("");
    w.silent = 7;
    EXPECT("");
    clock_ms += DNSNAME_LOOK_MS - 1;
    EXPECT("");
    does("0 198.51.100.9|2001:db8::9|", "0 ");
    clock_ms++;
    EXPECT(ADDR POINT("198.51.100.9 2001:db8::9"));

    T_CASE("one kind of address is gone");
    does("0 2001:db8::9|", "0 ");
    clock_ms += DNSNAME_LOOK_MS;
    w.silent++;
    EXPECT(ADDR POINT("2001:db8::9"));

    T_CASE("a failure is tried again, later each time");
    does("0 198.51.100.1|", "1 throttled|");
    clock_ms += DNSNAME_LOOK_MS;
    w.silent++;
    EXPECT(ADDR POINT("198.51.100.1"));
    for (i = 0; i < sizeof pauses / sizeof pauses[0]; i++) {
        clock_ms += pauses[i] * 1000LL - 1;
        EXPECT("");
        clock_ms++;
        EXPECT(ADDR POINT("198.51.100.1"));
    }
    T_CASE("the same address as before the failure is set again: half of it may have been done");
    does("0 2001:db8::9|", "0 ");
    clock_ms += 300000;
    EXPECT(ADDR POINT("2001:db8::9"));
    clock_ms += 3600000;
    EXPECT("");

    T_CASE("the addresses are not known for a while, and nothing has to be set after that");
    does("4 no answer|", "0 ");
    w.silent++;
    EXPECT(ADDR);
    does("0 2001:db8::9|", "0 ");
    clock_ms += 5000;
    EXPECT(ADDR);

    T_CASE("somebody fell silent in the middle of it");
    does("0 2001:db8::9|", "0 ");
    clock_ms += DNSNAME_LOOK_MS;
    w.silent++;
    dnsname_tick(w.d, clock_ms, 1, w.silent);
    w.silent++;
    dnsname_tick(w.d, clock_ms, 1, w.silent);
    EXPECT(ADDR);
    clock_ms += DNSNAME_LOOK_MS;
    EXPECT(ADDR);
    end(&w);
}

/* The other machine is the server now: whatever runs is killed, with what it has started. */
static void test_give_up(void)
{
    world_ w = keeper();
    long long until;
    const char *got;
    clock_ms = 1000000;
    T_CASE("after a handoff the name is never touched again");
    (void)calls();
    does("0 203.0.113.7|", "starts");
#ifdef _WIN32
    until = 0; /* only the program itself is killed there, and what it started goes on */
    got = "";
    (void)until;
    (void)got;
#else
    until = loop_now_ms() + 20000;
    {
        char all[300] = "";
        do {
            loop_run_once(w.l, 10);
            dnsname_tick(w.d, clock_ms, 1, 0);
            got = calls();
            snprintf(all + strlen(all), sizeof all - strlen(all), "%s", got);
        } while (strstr(all, "began|") == NULL && loop_now_ms() < until);
        T_EQ_STR(all, ADDR POINT("203.0.113.7") "began|");
    }
    dnsname_give_up(w.d);
    until = loop_now_ms() + 2000;
    while (loop_now_ms() < until) {
        loop_run_once(w.l, 10);
        dnsname_tick(w.d, clock_ms, 1, 5);
    }
    got = calls();
    T_EQ_STR(got, ""); /* neither "late" nor "ended" */
#endif
    dnsname_give_up(w.d);
    dnsname_threads_rest(w.d);
    does("0 198.51.100.1|", "0 ");
    clock_ms += 3600000;
    w.silent = 9;
    EXPECT("");
    wait_long(&w);
    end(&w);

    T_CASE("without --dns there is nothing");
    dnsname_tick(NULL, 0, 1, 1);
    T_EQ_INT(dnsname_wait_ms(NULL, 0, 77), 77);
    dnsname_threads_rest(NULL);
    dnsname_give_up(NULL);
    dnsname_stop(NULL);
    dnsname_free(NULL);
}

void suite_dnsname(void)
{
    const char *tmp = getenv("TMPDIR");
    unsigned long long r = 0;
    char path[640];
    test_names();
    test_program();
    test_parse();

    child_setup();
#ifdef _WIN32
    if (tmp == NULL)
        tmp = getenv("TEMP");
#endif
    T_ASSERT(crypto_random(&r, sizeof r) == 0);
    snprintf(files, sizeof files, "%s/openfsd-dnsname-%llx", tmp != NULL && tmp[0] ? tmp : "/tmp", r);
    set_var(FILES_VAR, files);
    log_set_level(LOG_ERROR);
    test_ask();
    (void)calls();
    test_keeper();
    test_give_up();
    log_set_level(LOG_INFO);
    set_var(FILES_VAR, "");
    snprintf(path, sizeof path, "%s.does", files);
    (void)remove(path);
    snprintf(path, sizeof path, "%s.calls", files);
    (void)remove(path);
}

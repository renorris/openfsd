/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "harness.h"
#include "suites.h"

#include "core/buf.h"
#include "core/json.h"
#include "core/log.h"
#include "core/slice.h"

void suite_slice(void)
{
    int i;
    int64_t v;
    uint64_t u;
    double d;

    T_CASE("slice_eq");
    T_ASSERT(slice_eq_cstr(slice_cstr("ABC"), "ABC"));
    T_ASSERT(!slice_eq_cstr(slice_cstr("ABC"), "ABCD"));
    T_ASSERT(slice_eq(slice_make(NULL, 0), slice_cstr("")));
    T_ASSERT(slice_has_prefix(slice_cstr("#APN123"), "#AP"));
    T_ASSERT(!slice_has_prefix(slice_cstr("#A"), "#AP"));
    T_EQ_SLICE(slice_drop(slice_cstr("abc"), 5), "");

    T_CASE("slice_next_line");
    {
        slice rest = slice_cstr("\n \t\r\n one\r\n\ntwo \n\r\nthree"), line;
        T_ASSERT(slice_next_line(&rest, &line));
        T_EQ_SLICE(line, " one");
        T_ASSERT(slice_next_line(&rest, &line));
        T_EQ_SLICE(line, "two ");
        T_ASSERT(slice_next_line(&rest, &line));
        T_EQ_SLICE(line, "three");
        T_ASSERT(!slice_next_line(&rest, &line));
        rest = slice_cstr("");
        T_ASSERT(!slice_next_line(&rest, &line));
        rest = slice_cstr("\n \n");
        T_ASSERT(!slice_next_line(&rest, &line));
    }

    T_CASE("slice_to_int");
    T_EQ_INT(slice_to_int(slice_cstr("101"), 0, 200, &i), 0);
    T_EQ_INT(i, 101);
    T_EQ_INT(slice_to_int(slice_cstr("-1"), -1, 12, &i), 0);
    T_EQ_INT(i, -1);
    T_EQ_INT(slice_to_int(slice_cstr("13"), -1, 12, &i), -1);
    T_EQ_INT(slice_to_int(slice_cstr(""), 0, 1, &i), -1);
    T_EQ_INT(slice_to_int(slice_cstr("-"), -5, 5, &i), -1);
    T_EQ_INT(slice_to_int(slice_cstr(" 1"), 0, 5, &i), -1);
    T_EQ_INT(slice_to_int(slice_cstr("1x"), 0, 5, &i), -1);

    T_CASE("slice_to_i64 limits");
    T_EQ_INT(slice_to_i64(slice_cstr("9223372036854775807"), &v), 0);
    T_ASSERT(v == INT64_MAX);
    T_EQ_INT(slice_to_i64(slice_cstr("-9223372036854775808"), &v), 0);
    T_ASSERT(v == INT64_MIN);
    T_EQ_INT(slice_to_i64(slice_cstr("9223372036854775808"), &v), -1);
    T_EQ_INT(slice_to_u64(slice_cstr("18446744073709551616"), 10, &u), -1);

    T_CASE("slice_to_u64 hex");
    T_EQ_INT(slice_to_u64(slice_cstr("88e4"), 16, &u), 0);
    T_EQ_INT(u, 0x88e4);
    T_EQ_INT(slice_to_u64(slice_cstr("0x10"), 16, &u), -1);

    T_CASE("slice_to_double");
    T_EQ_INT(slice_to_double(slice_cstr("41.0844150"), &d), 0);
    T_ASSERT(d > 41.084414 && d < 41.084416);
    T_EQ_INT(slice_to_double(slice_cstr("-73.1060790"), &d), 0);
    T_ASSERT(d < -73.106078 && d > -73.106080);
    T_EQ_INT(slice_to_double(slice_cstr("-0.0001"), &d), 0);
    T_ASSERT(d < 0 && d > -0.00011);
    T_EQ_INT(slice_to_double(slice_cstr(".5"), &d), 0);
    T_ASSERT(d == 0.5);
    T_EQ_INT(slice_to_double(slice_cstr("5."), &d), 0);
    T_ASSERT(d == 5.0);
    T_EQ_INT(slice_to_double(slice_cstr("1e5"), &d), -1);
    T_EQ_INT(slice_to_double(slice_cstr("nan"), &d), -1);
    T_EQ_INT(slice_to_double(slice_cstr("."), &d), -1);
    T_EQ_INT(slice_to_double(slice_cstr("-"), &d), -1);
    T_EQ_INT(slice_to_double(slice_cstr(""), &d), -1);

    T_CASE("slice_to_double rejects overflow to infinity");
    {
        char big[400];
        memset(big, '9', sizeof big);
        T_EQ_INT(slice_to_double(slice_make(big, sizeof big), &d), -1);
        big[0] = '-';
        T_EQ_INT(slice_to_double(slice_make(big, sizeof big), &d), -1);
        T_EQ_INT(slice_to_double(slice_make(big + 100, 300), &d), 0); /* 9.99e299 is finite */
        T_EQ_INT(slice_to_double(slice_cstr("inf"), &d), -1);
        T_EQ_INT(slice_to_double(slice_cstr("-nan"), &d), -1);
        T_EQ_INT(slice_to_double(slice_cstr("0x10"), &d), -1);
        T_EQ_INT(slice_to_double(slice_cstr(" 1"), &d), -1);
        T_EQ_INT(slice_to_double(slice_cstr("1 "), &d), -1);
        T_EQ_INT(slice_to_double(slice_cstr("1,5"), &d), -1); /* no locale decimal comma */
    }
}

static void test_json_hardening(void)
{
    json_tok t[16];
    buf b;
    static const char esc_nul[] = "\"ad\\\0min\"";
    static const char num_nul[] = "[1\0\0]";

    T_CASE("json rejects an escaped NUL byte");
    T_EQ_INT(json_parse(slice_make(esc_nul, sizeof esc_nul - 1u), t, 16), -1);
    T_EQ_INT(json_parse(slice_make(num_nul, sizeof num_nul - 1u), t, 16), -1);
    T_EQ_INT(json_parse(slice_cstr("\"\\u0000\""), t, 16), 1); /* tokenizes ... */
    {
        char out[8];
        T_EQ_INT(json_string(&t[0], out, sizeof out), -1);      /* ... but never decodes */
    }

    T_CASE("json numbers follow the RFC 8259 grammar");
    T_EQ_INT(json_parse(slice_cstr("[0, -0, 12, -3.25, 1e5, 2E-3, 6.02e+23]"), t, 16), 8);
    T_EQ_INT(json_parse(slice_cstr("[01]"), t, 16), -1);
    T_EQ_INT(json_parse(slice_cstr("[1.]"), t, 16), -1);
    T_EQ_INT(json_parse(slice_cstr("[.5]"), t, 16), -1);
    T_EQ_INT(json_parse(slice_cstr("[1e]"), t, 16), -1);
    T_EQ_INT(json_parse(slice_cstr("[1e+]"), t, 16), -1);
    T_EQ_INT(json_parse(slice_cstr("[-]"), t, 16), -1);
    T_EQ_INT(json_parse(slice_cstr("[1.2.3]"), t, 16), -1);
    T_EQ_INT(json_parse(slice_cstr("[1-2]"), t, 16), -1);
    T_EQ_INT(json_parse(slice_cstr("[+1]"), t, 16), -1);

    T_CASE("json numbers as doubles, and where a text is broken");
    {
        static const struct {
            const char *text;
            double want;
        } good[] = {{"1e5", 1e5}, {"-3.25", -3.25}, {"2E-3", 2e-3}, {"6.02e+23", 6.02e23}, {"0e999999999", 0},
                    {"1e-999999999", 0}, {"-0", 0}, {"1e308", 1e308}};
        static const char *const large[] = {"1e309", "-1e309", "12e999999999999999999"};
        size_t i, bad = 99;
        double v;
        for (i = 0; i < sizeof good / sizeof good[0]; i++) {
            T_EQ_INT(json_parse(slice_cstr(good[i].text), t, 16), 1);
            v = 7;
            T_EQ_INT(json_double(&t[0], &v), 0);
            T_ASSERT(v >= good[i].want - 1e-12 * (good[i].want < 0 ? -good[i].want : good[i].want) &&
                     v <= good[i].want + 1e-12 * (good[i].want < 0 ? -good[i].want : good[i].want));
        }
        for (i = 0; i < sizeof large / sizeof large[0]; i++) {
            T_EQ_INT(json_parse(slice_cstr(large[i]), t, 16), 1);
            T_EQ_INT(json_double(&t[0], &v), -1);
        }
        T_EQ_INT(json_parse(slice_cstr("\"1\""), t, 16), 1);
        T_EQ_INT(json_double(&t[0], &v), -1);
        T_EQ_INT(json_parse_at(slice_cstr("{\"a\": 1,\n \"b\" 2}"), t, 16, &bad), -1);
        T_EQ_INT(bad, 14);
        T_EQ_INT(json_parse_at(slice_cstr("[1, 2"), t, 16, &bad), -1);
        T_EQ_INT(bad, 5);
        T_EQ_INT(json_parse_at(slice_cstr("[1, 2]"), t, 16, &bad), 3);
        T_EQ_INT(json_parse_at(slice_make(NULL, 0), t, 16, &bad), -1);
        T_EQ_INT(bad, 0);
    }

    T_CASE("json output is always valid UTF-8");
    buf_init(&b, 256);
#define JW(in, want)                                    \
    do {                                                \
        buf_reset(&b);                                  \
        json_put_string_n(&b, in, sizeof in - 1u);      \
        T_EQ_MEM(b.p, b.len, want);                     \
    } while (0)
    JW("\xf0\x9f\x98\x80", "\"\xf0\x9f\x98\x80\"");             /* U+1F600 kept */
    JW("\xed\x9f\xbf", "\"\xed\x9f\xbf\"");                     /* U+D7FF kept */
    JW("\xf4\x8f\xbf\xbf", "\"\xf4\x8f\xbf\xbf\"");             /* U+10FFFF kept */
    JW("\xed\xa0\x80", "\"\xc3\xad\xc2\xa0\xc2\x80\"");          /* surrogate: Latin-1 */
    JW("\xe0\x80\x80", "\"\xc3\xa0\xc2\x80\xc2\x80\"");          /* overlong 3-byte */
    JW("\xf0\x80\x80\x80", "\"\xc3\xb0\xc2\x80\xc2\x80\xc2\x80\""); /* overlong 4-byte */
    JW("\xf4\x90\x80\x80", "\"\xc3\xb4\xc2\x90\xc2\x80\xc2\x80\""); /* > U+10FFFF */
    JW("\xc3", "\"\xc3\x83\"");                                 /* truncated */
#undef JW
    buf_free(&b);
}

static void test_log_escape(void)
{
    char out[64];
    static const char in[] = "N1 a\r\n2026 INFO  fake\x1b[31m\x7f\x9b\0z";

    T_CASE("log escapes control bytes");
    T_EQ_INT(log_escape(out, sizeof out, in, sizeof in - 1u), 44);
    T_EQ_STR(out, "N1 a\\r\\n2026 INFO  fake\\x1b[31m\\x7f\\x9b\\x00z");
    T_EQ_INT(log_escape(out, 8, "abc\ndef", 7), 7);
    T_EQ_STR(out, "abc\\nde");
    T_EQ_INT(log_escape(out, 6, "abc\ndef", 7), 5);
    T_EQ_STR(out, "abc\\n");
    T_EQ_INT(log_escape(out, 5, "abc\ndef", 7), 3); /* never splits an escape */
    T_EQ_STR(out, "abc");
}

typedef struct {
    int n;
    char last[256];
} log_seen;

static void log_collect(void *ud, log_level lvl, const char *line)
{
    log_seen *ls = ud;
    (void)lvl;
    ls->n++;
    snprintf(ls->last, sizeof ls->last, "%s", line);
}

static int each_who[4];
static unsigned long long each_more[4];
static int each_n;

static void each_say(int who, unsigned long long more)
{
    if (each_n < 4) {
        each_who[each_n] = who;
        each_more[each_n] = more;
    }
    each_n++;
}

static void test_log_each(void)
{
    log_each le;
    int i, k, ok = 0, bad = 0;
    T_CASE("log: lines about many people: each has their own number of lines, and a count of the rest");
    memset(&le, 0, sizeof le);
    each_n = 0;
    for (i = 0; i < 50; i++)
        ok += log_each_ok(&le, 7, 1000 + i, each_say);
    T_EQ_INT(ok, (int)LOG_EACH_LINES);
    T_EQ_INT(log_each_ok(&le, 8, 1100, each_say), 1);
    T_EQ_INT(log_each_ok(&le, 7, 1000 + LOG_EACH_WINDOW_MS - 1, each_say), 0);
    T_EQ_INT(each_n, 0);
    T_EQ_INT(log_each_ok(&le, 7, 1000 + LOG_EACH_WINDOW_MS, each_say), 1); /* a new minute */
    T_EQ_INT(each_n, 1);
    T_ASSERT(each_who[0] == 7 && each_more[0] == 31);
    log_each_end(&le, 1100 + LOG_EACH_WINDOW_MS, 0, each_say);
    T_EQ_INT(le.n, 1); /* 8's is over, and there is nothing to say about it */
    T_EQ_INT(each_n, 1);
    for (i = 0; i < 25; i++)
        (void)log_each_ok(&le, 7, 1200 + LOG_EACH_WINDOW_MS, each_say);
    log_each_end(&le, 0, 1, each_say);
    T_EQ_INT(each_n, 2);
    T_EQ_INT((int)each_more[1], 6);
    T_ASSERT(le.e == NULL && le.n == 0);

    T_CASE("log: more people than the table holds: every line is logged");
    for (k = 0; k < 2; k++)
        for (i = 0; i < (int)LOG_EACH_MAX + 100; i++)
            bad += log_each_ok(&le, i + 1, 5000, each_say) != 1;
    T_EQ_INT(bad, 0);
    T_EQ_INT(le.n, LOG_EACH_MAX);
    log_each_end(&le, 5000 + LOG_EACH_WINDOW_MS, 0, each_say);
    T_ASSERT(le.e == NULL);
    T_EQ_INT(each_n, 2);
}

static void test_log_limited(void)
{
    log_seen ls;
    log_limit ll;
    log_level was = log_get_level();
    int i;

    T_CASE("rate-limited log lines");
    memset(&ls, 0, sizeof ls);
    memset(&ll, 0, sizeof ll);
    log_set_sink(log_collect, &ls);
    log_set_level(LOG_INFO);
    for (i = 0; i < 25; i++)
        log_limited_info(&ll, 20000 + i, "refused 10.0.0.%d", i);
    T_EQ_INT(ls.n, LOG_LIMIT_LINES);
    T_ASSERT(strstr(ls.last, "refused 10.0.0.9") != NULL);
    log_limited_info(&ll, 20000 + LOG_LIMIT_WINDOW_MS - 1, "still the same window");
    T_EQ_INT(ls.n, LOG_LIMIT_LINES);
    /* the next window says how many were left out, then logs again */
    log_limited_info(&ll, 20000 + LOG_LIMIT_WINDOW_MS, "refused 10.0.0.99");
    T_EQ_INT(ls.n, LOG_LIMIT_LINES + 2);
    T_ASSERT(strstr(ls.last, "refused 10.0.0.99") != NULL);
    /* below the level: nothing, and nothing counted */
    log_set_level(LOG_WARN);
    log_limited_info(&ll, 20000 + LOG_LIMIT_WINDOW_MS + 1, "hidden");
    T_EQ_INT(ls.n, LOG_LIMIT_LINES + 2);
    T_EQ_INT((long long)ll.suppressed, 0);
    log_set_sink(NULL, NULL);
    log_set_level(was);
}

void suite_buf(void)
{
    buf b;

    T_CASE("buf append");
    buf_init(&b, 1024);
    buf_puts(&b, "$ER");
    buf_put_slice(&b, slice_cstr("server"));
    buf_putc(&b, ':');
    buf_put_i64(&b, -42);
    buf_putc(&b, ':');
    buf_put_u64(&b, 0);
    T_EQ_MEM(b.p, b.len, "$ERserver:-42:0");
    T_EQ_INT(b.err, 0);

    T_CASE("buf int64 min");
    buf_reset(&b);
    buf_put_i64(&b, INT64_MIN);
    T_EQ_MEM(b.p, b.len, "-9223372036854775808");

    T_CASE("buf fixed");
    buf_reset(&b);
    buf_put_fixed(&b, 41.084415, 7);
    T_EQ_MEM(b.p, b.len, "41.0844150");
    buf_reset(&b);
    buf_put_fixed(&b, -0.00004, 4);
    T_EQ_MEM(b.p, b.len, "0.0000"); /* no negative zero */
    buf_reset(&b);
    buf_put_fixed(&b, -0.00001, 2);
    T_EQ_MEM(b.p, b.len, "0.00");
    buf_reset(&b);
    buf_put_fixed(&b, 1.995, 0);
    T_EQ_MEM(b.p, b.len, "2");
    buf_reset(&b);
    buf_put_fixed(&b, 0.5, 1);
    T_EQ_MEM(b.p, b.len, "0.5");

    T_CASE("buf fixed near the range limit");
    buf_reset(&b);
    buf_put_fixed(&b, 8.9999999999e15, 9); /* fraction used to go negative: UB */
    T_EQ_MEM(b.p, b.len, "8999999999900000.000000000");
    buf_reset(&b);
    buf_put_fixed(&b, -8999999999999999.0, 9);
    T_EQ_MEM(b.p, b.len, "-8999999999999999.000000000");
    buf_reset(&b);
    buf_put_fixed(&b, 0.9999999999, 9);
    T_EQ_MEM(b.p, b.len, "1.000000000");
    buf_reset(&b);
    buf_put_fixed(&b, -179.999999, 5);
    T_EQ_MEM(b.p, b.len, "-180.00000");
    buf_reset(&b);
    buf_put_fixed(&b, 1e300, 5);
    T_EQ_MEM(b.p, b.len, "0");

    T_CASE("buf consume");
    buf_reset(&b);
    buf_puts(&b, "line1\r\nline2");
    buf_consume(&b, 7);
    T_EQ_MEM(b.p, b.len, "line2");
    buf_consume(&b, 100);
    T_EQ_INT(b.len, 0);
    buf_free(&b);

    T_CASE("buf limit is sticky");
    buf_init(&b, 8);
    buf_puts(&b, "12345678");
    T_EQ_INT(b.err, 0);
    buf_putc(&b, '9');
    T_EQ_INT(b.err, 1);
    T_EQ_INT(b.len, 8);
    buf_putc(&b, 'x');
    T_EQ_INT(b.len, 8);
    buf_reset(&b);
    T_EQ_INT(b.err, 0);
    buf_free(&b);

    test_json_hardening();
    test_log_escape();
    test_log_limited();
    test_log_each();
}

#include "harness.h"
#include "suites.h"

#include "core/buf.h"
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
}

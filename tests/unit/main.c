#include <stdarg.h>
#include <stdio.h>

#include "harness.h"
#include "suites.h"

int t_checks = 0;
int t_failures = 0;
const char *t_current = "";

void t_fail(const char *file, int line, const char *fmt, ...)
{
    va_list ap;
    t_failures++;
    fprintf(stderr, "FAIL %s:%d [%s] ", file, line, t_current);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

int main(void)
{
#define X(name) suite_##name();
    TEST_SUITES
#undef X
    printf("%d checks, %d failures\n", t_checks, t_failures);
    return t_failures == 0 ? 0 : 1;
}

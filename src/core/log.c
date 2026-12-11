#include "core/log.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static log_level g_level = LOG_INFO;

void log_set_level(log_level lvl) { g_level = lvl; }
log_level log_get_level(void) { return g_level; }

int log_parse_level(const char *s, log_level *out)
{
    if (strcmp(s, "debug") == 0) *out = LOG_DEBUG;
    else if (strcmp(s, "info") == 0) *out = LOG_INFO;
    else if (strcmp(s, "warn") == 0) *out = LOG_WARN;
    else if (strcmp(s, "error") == 0) *out = LOG_ERROR;
    else return -1;
    return 0;
}

void log_msg(log_level lvl, const char *fmt, ...)
{
    static const char *const names[] = {"DEBUG", "INFO ", "WARN ", "ERROR"};
    char ts[32];
    time_t now;
    struct tm *tm;
    va_list ap;

    if (lvl < g_level)
        return;
    now = time(NULL);
    tm = gmtime(&now); /* single-threaded logger; see AGENTS.md */
    if (tm == NULL || strftime(ts, sizeof ts, "%Y-%m-%dT%H:%M:%SZ", tm) == 0)
        ts[0] = '\0';
    fprintf(stderr, "%s %s ", ts, names[lvl]);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

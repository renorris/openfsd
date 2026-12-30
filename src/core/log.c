/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "core/log.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/atomic.h"
#include "text/common.h"


/* Set by one thread while others log: a program may start a second adapter. */
static a32 g_level = {LOG_INFO};

void log_set_level(log_level lvl) { a32_store(&g_level, (uint32_t)lvl); }
log_level log_get_level(void) { return (log_level)a32_load(&g_level); }

int log_parse_level(const char *s, log_level *out)
{
    if (strcmp(s, "debug") == 0) *out = LOG_DEBUG;
    else if (strcmp(s, "info") == 0) *out = LOG_INFO;
    else if (strcmp(s, "warn") == 0) *out = LOG_WARN;
    else if (strcmp(s, "error") == 0) *out = LOG_ERROR;
    else return -1;
    return 0;
}

size_t log_escape(char *out, size_t cap, const char *in, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    size_t i, o = 0;
    if (cap == 0)
        return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)in[i];
        char e[4];
        size_t k = 2;
        e[0] = '\\';
        if (c == '\r')
            e[1] = 'r';
        else if (c == '\n')
            e[1] = 'n';
        else if (c == '\t')
            e[1] = 't';
        else if (c < 0x20 || c >= 0x7f) {
            e[1] = 'x';
            e[2] = hex[c >> 4];
            e[3] = hex[c & 15];
            k = 4;
        } else {
            e[0] = (char)c;
            k = 1;
        }
        if (k > cap - 1u - o)
            break;
        memcpy(out + o, e, k);
        o += k;
    }
    out[o] = '\0';
    return o;
}

static size_t put_digits(char *out, long long v, int width)
{
    int i;
    for (i = width - 1; i >= 0; i--) {
        out[i] = (char)('0' + (int)(v % 10));
        v /= 10;
    }
    return (size_t)width;
}

/* "YYYY-MM-DDTHH:MM:SSZ" (20 bytes, no NUL) computed without gmtime(),
 * whose static result is not thread-safe (days-to-civil, proleptic
 * Gregorian). Years outside 0..9999 are clamped. */
static size_t utc_format(char *out, long long t)
{
    long long days = t / 86400, secs = t % 86400, z, era, doe, yoe, doy, mp, y, m, d;
    size_t o = 0;
    if (secs < 0) {
        secs += 86400;
        days--;
    }
    z = days + 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = z - era * 146097;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y = yoe + era * 400 + (m <= 2);
    if (y < 0)
        y = 0;
    if (y > 9999)
        y = 9999;
    o += put_digits(out + o, y, 4);
    out[o++] = '-';
    o += put_digits(out + o, m, 2);
    out[o++] = '-';
    o += put_digits(out + o, d, 2);
    out[o++] = 'T';
    o += put_digits(out + o, secs / 3600, 2);
    out[o++] = ':';
    o += put_digits(out + o, secs / 60 % 60, 2);
    out[o++] = ':';
    o += put_digits(out + o, secs % 60, 2);
    out[o++] = 'Z';
    return o;
}

static log_sink g_sink;
static void *g_sink_ud;

static void log_vmsg(log_level lvl, const char *fmt, va_list ap) OPENFSD_PRINTF(2, 0);

static void log_vmsg(log_level lvl, const char *fmt, va_list ap)
{
    static const char *const names[] = {"DEBUG", "INFO ", "WARN ", "ERROR"};
    char msg[LOG_MAX_MSG];
    char line[48 + 4u * LOG_MAX_MSG];
    size_t n, len;
    int r;

    if (lvl < log_get_level())
        return;
    if ((unsigned)lvl > (unsigned)LOG_ERROR)
        lvl = LOG_ERROR;
    r = vsnprintf(msg, sizeof msg, fmt, ap);
    msg[sizeof msg - 1u] = '\0'; /* pre-C99 runtimes may not terminate on truncation */
    n = r < 0 ? strlen(msg) : (size_t)r < sizeof msg ? (size_t)r : sizeof msg - 1u;

    len = utc_format(line, (long long)time(NULL));
    line[len++] = ' ';
    memcpy(line + len, names[lvl], 5);
    len += 5;
    line[len++] = ' ';
    len += log_escape(line + len, sizeof line - len - 4u, msg, n);
    if (r < 0 || (size_t)r >= sizeof msg) {
        memcpy(line + len, "...", 3);
        len += 3;
    }
    line[len++] = '\n';
    if (g_sink != NULL) {
        line[len - 1u] = '\0';
        g_sink(g_sink_ud, lvl, line);
        return;
    }
    fwrite(line, 1, len, stderr);
}

void log_msg(log_level lvl, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    log_vmsg(lvl, fmt, ap);
    va_end(ap);
}

void log_limited(log_limit *ll, log_level lvl, long long now_ms, const char *fmt, ...)
{
    va_list ap;
    if (lvl < log_get_level())
        return;
    if (now_ms - ll->window_ms >= LOG_LIMIT_WINDOW_MS || now_ms < ll->window_ms) {
        if (ll->suppressed > 0)
            log_msg(lvl, TE(common_log_more_not_logged), ll->suppressed);
        ll->window_ms = now_ms;
        ll->lines = 0;
        ll->suppressed = 0;
    }
    if (ll->lines >= LOG_LIMIT_LINES) {
        ll->suppressed++;
        return;
    }
    ll->lines++;
    va_start(ap, fmt);
    log_vmsg(lvl, fmt, ap);
    va_end(ap);
}

void log_each_end(log_each *le, long long now_ms, int all, log_each_more say)
{
    size_t i = 0;
    while (i < le->n) {
        log_each_one *o = &le->e[i];
        if (!all && now_ms - o->since_ms < LOG_EACH_WINDOW_MS) {
            i++;
            continue;
        }
        if (o->more > 0)
            say(o->who, o->more);
        *o = le->e[--le->n];
    }
    if (le->n == 0 && le->e != NULL) {
        free(le->e);
        memset(le, 0, sizeof *le);
    }
}

int log_each_ok(log_each *le, int who, long long now_ms, log_each_more say)
{
    log_each_one *o;
    size_t i;
    log_each_end(le, now_ms, 0, say);
    for (i = 0; i < le->n; i++) {
        o = &le->e[i];
        if (o->who != who)
            continue;
        if (o->lines >= LOG_EACH_LINES) {
            o->more++;
            return 0;
        }
        o->lines++;
        return 1;
    }
    if (le->n == le->cap) {
        size_t cap = le->cap != 0 ? le->cap * 2u : 16u;
        if (cap > LOG_EACH_MAX || (o = realloc(le->e, cap * sizeof *o)) == NULL)
            return 1;
        le->e = o;
        le->cap = cap;
    }
    o = &le->e[le->n++];
    o->who = who;
    o->lines = 1;
    o->more = 0;
    o->since_ms = now_ms;
    return 1;
}

void log_set_sink(log_sink fn, void *ud)
{
    g_sink_ud = ud;
    g_sink = fn;
}

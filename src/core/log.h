/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Leveled logging to stderr: `2026-12-11T16:42:00Z INFO  message`.
 *
 * Messages often carry client bytes (callsigns, client names, kick reasons),
 * so the formatted message is escaped before it is written: control bytes,
 * DEL and bytes >= 0x80 become \r \n \t or \xNN. A client can therefore
 * never start a forged log line or send terminal escape sequences. Each
 * line is written with a single stdio call, and nothing here uses static
 * libc state, so worker threads may log too.
 */
#ifndef OPENFSD_CORE_LOG_H
#define OPENFSD_CORE_LOG_H

#include <stddef.h>

typedef enum { LOG_DEBUG = 0, LOG_INFO = 1, LOG_WARN = 2, LOG_ERROR = 3 } log_level;

/* Longest message kept, before escaping; longer ones end in "...". */
#define LOG_MAX_MSG 2048u

void log_set_level(log_level lvl);
log_level log_get_level(void);
/* Parses "debug", "info", "warn", "error". Returns 0 on success. */
int log_parse_level(const char *s, log_level *out);

#if defined(__GNUC__) || defined(__clang__)
#define OPENFSD_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#define OPENFSD_PRINTF(a, b)
#endif

void log_msg(log_level lvl, const char *fmt, ...) OPENFSD_PRINTF(2, 3);

/* Send finished lines (timestamp, level, escaped message; no newline) to
 * fn instead of stderr; NULL restores stderr. Process-wide: set it before
 * other threads log (the adapter library hands lines to its host application). */
typedef void (*log_sink)(void *ud, log_level lvl, const char *line);
void log_set_sink(log_sink fn, void *ud);

/* Escape n bytes of `in` into out as described above. Writes at most cap-1
 * bytes plus a NUL (cap > 0), never splits an escape, and returns the number
 * of bytes written before the NUL. */
size_t log_escape(char *out, size_t cap, const char *in, size_t n);

/* Rate-limited logging for lines an attacker can cause (refused logins,
 * connection limits): at most LOG_LIMIT_LINES per LOG_LIMIT_WINDOW_MS per
 * limiter; the rest are counted, and the count is logged when the next
 * window opens. One zeroed limiter per kind of line; not thread-safe (the
 * loop thread owns its limiters). now_ms: any monotonic clock in ms. */
#define LOG_LIMIT_LINES 10u
#define LOG_LIMIT_WINDOW_MS 10000
typedef struct {
    long long window_ms;
    unsigned lines;
    unsigned long long suppressed;
} log_limit;
void log_limited(log_limit *ll, log_level lvl, long long now_ms, const char *fmt, ...) OPENFSD_PRINTF(4, 5);
#define log_limited_info(ll, now_ms, ...) log_limited((ll), LOG_INFO, (now_ms), __VA_ARGS__)

/* The same for lines that are each about somebody (an account's logins): every
 * one of them has their own, LOG_EACH_LINES per LOG_EACH_WINDOW_MS, so that
 * nobody's line is lost because of somebody else's. The table (zeroed: empty)
 * holds whoever had a line within the window, at most LOG_EACH_MAX of them;
 * with more than that every line is logged. */
#define LOG_EACH_LINES 20u
#define LOG_EACH_WINDOW_MS 60000
#define LOG_EACH_MAX 4096u
typedef struct {
    int who;
    unsigned lines;
    unsigned long long more;
    long long since_ms;
} log_each_one;
typedef struct {
    log_each_one *e;
    size_t n, cap;
} log_each;
/* Logs that so many more lines of who were left out. */
typedef void (*log_each_more)(int who, unsigned long long more);
/* 1: log this line. 0: it was one too many, and is counted. Windows that are over
 * end here too. */
int log_each_ok(log_each *le, int who, long long now_ms, log_each_more say);
/* Ends the windows that are over: now and then, so that the counts are logged
 * even if nobody has a line any more. all: every window, and the table is freed. */
void log_each_end(log_each *le, long long now_ms, int all, log_each_more say);

#define log_debug(...) log_msg(LOG_DEBUG, __VA_ARGS__)
#define log_info(...) log_msg(LOG_INFO, __VA_ARGS__)
#define log_warn(...) log_msg(LOG_WARN, __VA_ARGS__)
#define log_error(...) log_msg(LOG_ERROR, __VA_ARGS__)

#endif

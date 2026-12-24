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

#define log_debug(...) log_msg(LOG_DEBUG, __VA_ARGS__)
#define log_info(...) log_msg(LOG_INFO, __VA_ARGS__)
#define log_warn(...) log_msg(LOG_WARN, __VA_ARGS__)
#define log_error(...) log_msg(LOG_ERROR, __VA_ARGS__)

#endif

/* Leveled logging to stderr: `2026-12-11T16:42:00Z INFO  message`. */
#ifndef OPENFSD_CORE_LOG_H
#define OPENFSD_CORE_LOG_H

typedef enum { LOG_DEBUG = 0, LOG_INFO = 1, LOG_WARN = 2, LOG_ERROR = 3 } log_level;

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

#define log_debug(...) log_msg(LOG_DEBUG, __VA_ARGS__)
#define log_info(...) log_msg(LOG_INFO, __VA_ARGS__)
#define log_warn(...) log_msg(LOG_WARN, __VA_ARGS__)
#define log_error(...) log_msg(LOG_ERROR, __VA_ARGS__)

#endif

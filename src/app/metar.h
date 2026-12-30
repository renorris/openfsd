/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Weather reports (METARs) for the clients of both protocols, fetched from
 * a public source with curl as a child process (docs/operations.md, "Weather
 * reports").
 *
 * The source is somebody else's free service, so what clients do never
 * decides how often it is asked:
 *   - a station is fetched at most once in METAR_REPORT_MS (METAR_UNKNOWN_MS
 *     without a report, METAR_FAIL_MS after a failure); requests in between
 *     get what that fetch brought, and requests during a fetch wait for it;
 *   - all stations together are fetched at most METAR_PER_MIN times a
 *     minute, after a burst of METAR_BURST;
 *   - after METAR_FAILS failures in a row nothing is fetched for a while,
 *     then one station at a time, longer each time, until one works again.
 * Its text is not trusted: metar_parse takes one report out of it, printable
 * ASCII of bounded length.
 *
 * Everything here is the loop thread's; only curl is waited for elsewhere,
 * on threads of its own (at most four, while there are fetches), so a slow
 * source never holds up a login.
 */
#ifndef OPENFSD_APP_METAR_H
#define OPENFSD_APP_METAR_H

#include <stddef.h>

#include "core/buf.h"
#include "core/slice.h"
#include "fsd/server.h"
#include "net/loop.h"

/* The source v1.0 used: two lines, the time and the report. */
#define METAR_URL_DEFAULT "https://tgftp.nws.noaa.gov/data/observations/metar/stations/{station}.TXT"
#define METAR_PLACEHOLDER "{station}"

#define METAR_TEXT_MAX 500u         /* longest report given to a client; the rest is cut at a word */
#define METAR_BODY_MAX 16384        /* longest answer of the source */
#define METAR_REPORT_MS (5 * 60000)
#define METAR_UNKNOWN_MS (2 * 60000)
#define METAR_FAIL_MS 60000
#define METAR_BURST 40
#define METAR_PER_MIN 60
#define METAR_FAILS 3
#define METAR_PAUSE_MS 30000        /* doubles up to METAR_PAUSE_MAX_MS */
#define METAR_PAUSE_MAX_MS (10 * 60000)

typedef struct {
    const char *url;            /* with METAR_PLACEHOLDER; "off"; NULL or "": METAR_URL_DEFAULT */
    /* For tests; 0 and NULL otherwise. */
    const char *curl;           /* the program; NULL: the installed curl */
    int timeout_s;              /* a fetch may take this long (10) */
    long long (*now_ms)(void);  /* loop_now_ms */
} metar_config;

typedef struct {
    int up;                                       /* 0: curl is missing, or the last METAR_FAILS fetches failed */
    unsigned long long with_report, without;      /* requests answered */
    unsigned long long ok, unknown, failed;       /* fetches finished */
    unsigned long long started;                   /* fetches */
} metar_stats;

typedef struct metar metar;

/* NULL if url can be used, else what is wrong with it. */
const char *metar_url_problem(const char *url);
/* The report of station in the source's answer, out of any of its lines:
 * "[METAR|SPECI] [COR] EIDW 231230Z ...". Written from the station on, with
 * control characters, non-ASCII and colons as spaces. 0, or -1 if there is
 * none. out holds METAR_TEXT_MAX + 1 bytes. */
int metar_parse(slice body, const char *station, char *out);

/* Start (log line). Without curl it still starts, and has no
 * reports. NULL out of memory or on a bad url. */
metar *metar_new(loop *l, const metar_config *c);
/* The servers' hook (fsd_metar_fn, ctx: the metar). */
void metar_lookup(void *ctx, const char *station, fsd_metar_done done, void *ud);
void metar_get_stats(const metar *m, metar_stats *out);
/* The threads that wait for curl, as workers_wait_ms, workers_tick and
 * workers_rest. m may be NULL. */
int metar_threads_wait_ms(metar *m, long long now_ms, int max_ms);
void metar_threads_tick(metar *m, long long now_ms);
void metar_threads_rest(metar *m);
/* The openfsd_metar_* series; nothing when it is off (ctx: the metar). */
void metar_metrics_cb(void *ctx, buf *out);
/* Kill the running fetches and answer everyone who waits (no report); so are
 * all requests from now on. Before the servers stop. */
void metar_stop(metar *m);
void metar_free(metar *m);

#endif

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The forecast of the winds aloft for the sweatbox, the world on a grid (sweatbox/wind.h), fetched from a weather
 * service with curl as a child process (docs/operations.md, "Winds aloft").
 *
 * The source is somebody else's free service. It is asked only while somebody asks here (a sweatbox session with real weather),
 * once for each forecast, which is 2 MB every six hours: the wind at 00, 06, 12 or 18 UTC is always the one that the run of twelve
 * hours before says, so that a time has one wind and no other. When that run is missing it is the one of six or twelve
 * hours earlier. What was fetched is also kept as a file, for the next start. After a failure nothing is fetched for a while, longer
 * each time.
 *
 * Of a file only the pieces with winds and temperatures are fetched: its index, a file beside it with ".idx" behind its name, says where they
 * are. That is how NOAA lays out its GFS model, on all the servers that have it.
 *
 * Everything here is the loop thread's; fetching and unpacking is done on a thread of its own.
 */
#ifndef OPENFSD_APP_WINDS_H
#define OPENFSD_APP_WINDS_H

#include "core/buf.h"
#include "net/loop.h"
#include "sweatbox/wind.h"

/* NOAA's own copy at Amazon: public domain, for everybody, without an account (https://registry.opendata.aws/noaa-gfs-bdp-pds/).
 * {date} 20261229 and {hour} 06: when the run began; {step} 012: hours from then on. */
#define WINDS_URL_DEFAULT "https://noaa-gfs-bdp-pds.s3.amazonaws.com/gfs.{date}/{hour}/atmos/gfs.t{hour}z.pgrb2.1p00.f{step}"
#define WINDS_AHEAD_H 12
#define WINDS_TRIES 3                       /* runs: 12, 18 and 24 hours before */
#define WINDS_BYTES_MAX (32u * 1024u * 1024u) /* of one forecast; a quarter of a degree is 16 MB */
#define WINDS_PAUSE_MS (10 * 60000)         /* after a failure; doubles up to */
#define WINDS_PAUSE_MAX_MS (60 * 60000)

typedef struct {
    const char *url;            /* with the three words in it; "off"; NULL or "": WINDS_URL_DEFAULT */
    const char *dir;            /* where the files are kept; NULL: they are not */
    /* For tests; 0 and NULL otherwise. */
    const char *curl;           /* the program; NULL: the installed curl */
    int timeout_s;              /* of one program's run (120) */
    long long (*now_ms)(void);  /* loop_now_ms */
} winds_config;

typedef struct {
    int up;                                 /* 0: curl is missing, or the last fetch failed */
    unsigned long long fetched, from_disk, failed;
    unsigned long long bytes;               /* fetched */
} winds_stats;

typedef struct winds winds;

/* NULL if url can be used, else what is wrong with it. */
const char *winds_url_problem(const char *url);
/* The address of the forecast for a time, by the n-th run (0: twelve hours before). */
void winds_address(const char *url, int64_t valid, int n, char *out, size_t cap);

winds *winds_new(loop *l, const winds_config *c); /* NULL: out of memory, or a bad url. Fetches nothing yet */
/* The servers' hook (v2srv_winds_fn, ctx: the winds). valid: Unix seconds, a multiple of SBX_WIND_STEP_S. 1: *out has a reference for the
 * caller; 0: it is on its way, ask again; -1: it cannot be had now. */
int winds_get(void *ctx, int64_t valid, const sbx_windgrid **out);
void winds_get_stats(const winds *w, winds_stats *out);
/* The thread that waits for curl, as workers_wait_ms, workers_tick and workers_rest. w may be NULL. */
int winds_threads_wait_ms(winds *w, long long now_ms, int max_ms);
void winds_threads_tick(winds *w, long long now_ms);
void winds_threads_rest(winds *w);
void winds_metrics_cb(void *ctx, buf *out);     /* the openfsd_winds_* series; nothing when it is off */
void winds_stop(winds *w);                      /* kills what runs; from now on nothing is fetched */
void winds_free(winds *w);

#endif

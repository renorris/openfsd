/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The forecast of the winds aloft: see winds.h. */
#include "app/winds.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/curl.h"
#include "core/log.h"
#include "core/metrics.h"
#include "net/child.h"
#include "net/fs.h"
#include "net/workers.h"
#include "sweatbox/windgrib.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */
#include "text/server.h"

#define URL_MAX 512u
#define PATH_MAX_ 1100u
#define KEPT 4u                  /* forecasts in memory: two are in use as a rule */
#define INDEX_MAX (1024u * 1024u)
#define OLD_S (2 * 86400)        /* files of times so long ago are deleted */

typedef struct {
    int64_t valid;               /* 0: free */
    const sbx_windgrid *g;       /* NULL: not there */
    long long used_ms;
} kept;

struct winds {
    char url[URL_MAX];
    char dir[1000];
    char curl[1024];             /* "": missing */
    int off;
    int asked;                   /* somebody wanted something: said once in the log where it comes from */
    int timeout_s;
    long long (*now_ms)(void);
    loop *l;
    workers *w;                  /* one thread, from the first question on; NULL: not yet, or no more */
    kept k[KEPT];
    int running;
    long long pause_ms, retry_ms;
    winds_stats st;
    mutex_t mu;
    int stopping;                /* mu: read by the thread */
};

typedef struct {
    job base;
    winds *w;
    int64_t valid;
    /* the result */
    sbx_windgrid *g;             /* NULL: why */
    int from_disk;
    size_t bytes;
    char why[128];
} fetch;

/* ---- the address --------------------------------------------------------------------------- */

static const char *const words[3] = {"{date}", "{hour}", "{step}"};

const char *winds_url_problem(const char *url)
{
    const char *host = strncmp(url, "https://", 8) == 0 ? url + 8 : strncmp(url, "http://", 7) == 0 ? url + 7 : NULL, *path, *p;
    int i;
    if (host == NULL)
        return TE(server_metar_log_url_scheme);
    if (strlen(url) >= URL_MAX - 64u) /* what the words stand for can be longer, and ".idx" comes behind it */
        return TE(server_metar_log_url_too_long);
    for (p = url; *p; p++)
        if (*p < 0x21 || *p > 0x7e || *p == '"' || *p == '\\')
            return TE(server_metar_log_url_bad_character);
    path = strchr(host, '/');
    for (i = 0; i < 3; i++) {
        p = strstr(url, words[i]);
        if (p == NULL)
            return TE(server_winds_log_url_words);
        if (path == NULL || path == host || p < path)
            return TE(server_winds_log_url_words_in_host);
    }
    if (memchr(host, '@', (size_t)(path - host)) != NULL)
        return TE(server_metar_log_url_password);
    return NULL;
}

void winds_address(const char *url, int64_t valid, int n, char *out, size_t cap)
{
    int step = WINDS_AHEAD_H + 6 * n, i;
    char run[17], value[3][12];
    size_t len = 0;
    fs_utc_stamp((long long)(valid - (int64_t)step * 3600), run); /* 20261229T060000Z */
    snprintf(value[0], sizeof value[0], "%.8s", run);
    snprintf(value[1], sizeof value[1], "%.2s", run + 9);
    snprintf(value[2], sizeof value[2], "%03d", step);
    while (*url != '\0' && len + 1u < cap) {
        for (i = 0; i < 3 && strncmp(url, words[i], 6) != 0; i++) {
        }
        if (i < 3) {
            size_t k = strlen(value[i]);
            k = k < cap - len - 1u ? k : cap - len - 1u;
            memcpy(out + len, value[i], k);
            len += k;
            url += 6;
        } else
            out[len++] = *url++;
    }
    out[len] = '\0';
}

/* ---- on the thread ------------------------------------------------------------------------------ */

static int stopping(void *ud)
{
    winds *w = ud;
    int s;
    mutex_lock(&w->mu);
    s = w->stopping;
    mutex_unlock(&w->mu);
    return s;
}

static const char *grib_problem(int rc)
{
    switch (rc) {
    case SBX_GRIB_NOT: return TE(server_winds_log_why_not_grib);
    case SBX_GRIB_DAMAGED: return TE(server_winds_log_why_damaged);
    case SBX_GRIB_PACKING: return TE(server_winds_log_why_packing);
    case SBX_GRIB_REGION: return TE(server_winds_log_why_region);
    case SBX_GRIB_NO_WIND: return TE(server_winds_log_why_no_wind);
    case SBX_GRIB_MEMORY: return TE(server_metar_log_why_no_memory);
    default: return TE(server_winds_log_why_time);
    }
}

/* Out of a file's bytes, if they are for that time. */
static int use(fetch *f, const buf *b)
{
    int rc = sbx_grib_winds(buf_slice(b), &f->g);
    if (rc == SBX_GRIB_OK && sbx_windgrid_valid(f->g) != f->valid) {
        sbx_windgrid_drop(f->g);
        f->g = NULL;
        rc = SBX_GRIB_TIMES;
    }
    if (rc != SBX_GRIB_OK)
        snprintf(f->why, sizeof f->why, "%s", grib_problem(rc));
    return rc == SBX_GRIB_OK;
}

#define NAME "winds-" /* winds-2026122912.grib2: for that time */
#define NAME_LEN (sizeof NAME - 1u + 10u + 6u)

static int path_of(const winds *w, int64_t valid, const char *more, char *out, size_t cap)
{
    char t[17];
    fs_utc_stamp((long long)valid, t);
    return w->dir[0] != '\0' && snprintf(out, cap, "%s/" NAME "%.8s%.2s.grib2%s", w->dir, t, t + 9, more) < (int)cap ? 0 : -1;
}

static int from_disk(fetch *f)
{
    char path[PATH_MAX_], part[16384];
    buf b;
    FILE *in;
    size_t n;
    int ok = 0;
    if (path_of(f->w, f->valid, "", path, sizeof path) != 0 || (in = fopen(path, "rb")) == NULL)
        return 0;
    buf_init(&b, WINDS_BYTES_MAX);
    while ((n = fread(part, 1, sizeof part, in)) > 0)
        buf_put(&b, part, n);
    fclose(in);
    ok = !b.err && use(f, &b);
    buf_free(&b);
    if (!ok)
        (void)remove(path); /* damaged: it is fetched again */
    return ok;
}

typedef struct {
    const winds *w;
    char before[11];     /* "2026122712": names up to that are old */
} cleaning;

static void clean(void *ctx, const char *name)
{
    const cleaning *c = ctx;
    char path[PATH_MAX_];
    const char *t = name + sizeof NAME - 1u;
    if (strlen(name) == NAME_LEN && strncmp(name, NAME, sizeof NAME - 1u) == 0 && strspn(t, "0123456789") == 10u &&
        strcmp(t + 10, ".grib2") == 0 && strncmp(t, c->before, 10) < 0 && snprintf(path, sizeof path, "%s/%s", c->w->dir, name) < (int)sizeof path)
        (void)remove(path);
}

/* If it cannot be written, it is fetched again after the next start. */
static void to_disk(const fetch *f, const buf *b)
{
    char path[PATH_MAX_], next[PATH_MAX_], t[17];
    cleaning c;
    FILE *out;
    int ok;
    if (path_of(f->w, f->valid, "", path, sizeof path) != 0 || path_of(f->w, f->valid, ".new", next, sizeof next) != 0)
        return;
    (void)fs_mkdir(f->w->dir);
    out = fopen(next, "wb");
    if (out == NULL)
        return;
    ok = fwrite(b->p, 1, b->len, out) == b->len && file_sync(out) == 0;
    ok = fclose(out) == 0 && ok;
    if (!ok || file_replace(next, path) != 0)
        (void)remove(next);
    fs_utc_stamp((long long)(f->valid - OLD_S), t);
    c.w = f->w;
    snprintf(c.before, sizeof c.before, "%.8s%.2s", t, t + 9);
    (void)fs_list_dir(f->w->dir, clean, &c);
}

/* Run curl for these pieces of an address (n 0: all of it), one after the other over one connection: its result. */
static int run(winds *w, const char *url, const sbx_grib_piece *p, size_t n, size_t most, buf *out)
{
    enum { EACH = 18 };
    const char *argv[4 + EACH * SBX_GRIB_PIECES_MAX];
    char range[SBX_GRIB_PIECES_MAX][48], max_time[16];
    size_t i, k = 0;
    child_spec c;
    snprintf(max_time, sizeof max_time, "%d", w->timeout_s);
    argv[k++] = w->curl;
    argv[k++] = "-q"; /* first: no .curlrc */
    argv[k++] = "--fail-early";
    for (i = 0; i < (n > 0 ? n : 1u); i++) {
        if (i > 0)
            argv[k++] = "--next";
        argv[k++] = "-sf";
        argv[k++] = "--globoff";
        argv[k++] = "--proto"; /* and redirects are not followed at all */
        argv[k++] = url[4] == 's' ? "=https" : "=http";
        argv[k++] = "--connect-timeout";
        argv[k++] = "10";
        argv[k++] = "--max-time";
        argv[k++] = max_time;
        argv[k++] = "--max-filesize";
        argv[k++] = "33554432";
        if (n > 0) {
            if (p[i].to == UINT64_MAX)
                snprintf(range[i], sizeof range[i], "%llu-", (unsigned long long)p[i].from);
            else
                snprintf(range[i], sizeof range[i], "%llu-%llu", (unsigned long long)p[i].from, (unsigned long long)p[i].to);
            argv[k++] = "--range";
            argv[k++] = range[i];
        }
        argv[k++] = "--url";
        argv[k++] = url;
    }
    argv[k] = NULL;
    memset(&c, 0, sizeof c);
    c.argv = argv;
    c.env = curl_env;
    c.timeout_ms = w->timeout_s * 1000 + 1000;
    c.stop = stopping;
    c.ud = w;
    buf_init(out, most);
    return child_run(&c, out);
}

enum { GOT, NEXT_RUN, FAILED };

static int from_source(fetch *f, int n)
{
    sbx_grib_piece piece[SBX_GRIB_PIECES_MAX];
    char url[URL_MAX + 8u];
    size_t len, pieces = 0;
    int code, ok = 0;
    buf b;
    winds_address(f->w->url, f->valid, n, url, URL_MAX);
    len = strlen(url);
    memcpy(url + len, ".idx", 5);
    code = run(f->w, url, NULL, 0, INDEX_MAX, &b);
    if (code == 0)
        pieces = sbx_grib_pieces(buf_slice(&b), piece);
    buf_free(&b);
    if (code == 0 && pieces == 0) {
        snprintf(f->why, sizeof f->why, "%s", TE(server_winds_log_why_no_index));
        return FAILED;
    }
    if (code == 0) {
        url[len] = '\0';
        code = run(f->w, url, piece, pieces, WINDS_BYTES_MAX, &b);
        f->bytes = b.len;
        ok = code == 0 && !b.err && use(f, &b);
        if (ok)
            to_disk(f, &b);
        buf_free(&b);
        if (code == 0)
            return ok ? GOT : FAILED;
    }
    if (code == 22) { /* the server has no such file */
        snprintf(f->why, sizeof f->why, "%s", TE(server_winds_log_why_not_there));
        return NEXT_RUN;
    }
    if (curl_problem(code) != NULL)
        snprintf(f->why, sizeof f->why, "%s", curl_problem(code));
    else
        snprintf(f->why, sizeof f->why, TE(server_metar_log_why_exit_code), code);
    return FAILED;
}

static void fetch_run(job *j)
{
    fetch *f = (fetch *)j;
    int n, rc = NEXT_RUN;
    f->from_disk = from_disk(f);
    if (f->from_disk)
        return;
    if (f->w->curl[0] == '\0') {
        snprintf(f->why, sizeof f->why, "%s", TE(server_winds_log_why_no_curl));
        return;
    }
    for (n = 0; n < WINDS_TRIES && rc == NEXT_RUN && !stopping(f->w); n++)
        rc = from_source(f, n);
}

/* ---- on the loop ------------------------------------------------------------------------------------ */

static kept *room(winds *w)
{
    kept *best = &w->k[0];
    size_t i;
    for (i = 0; i < KEPT; i++) {
        if (w->k[i].valid == 0)
            return &w->k[i];
        if (w->k[i].used_ms < best->used_ms)
            best = &w->k[i];
    }
    sbx_windgrid_drop(best->g);
    memset(best, 0, sizeof *best);
    return best;
}

static void fetch_done(job *j)
{
    fetch *f = (fetch *)j;
    winds *w = f->w;
    long long now = w->now_ms();
    w->running = 0;
    if (f->g != NULL) {
        kept *k = room(w);
        k->valid = f->valid;
        k->g = f->g;
        k->used_ms = now;
        if (f->from_disk)
            w->st.from_disk++;
        else {
            char t[17];
            fs_utc_stamp((long long)f->valid, t);
            w->st.fetched++;
            w->st.bytes += f->bytes;
            if (!w->st.up)
                log_info(TE(server_winds_log_source_works));
            log_info(TE(server_winds_log_fetched), t, (unsigned long)(f->bytes / 1024u));
            w->st.up = 1;
        }
        w->pause_ms = 0;
    } else if (!stopping(w)) {
        w->st.failed++;
        w->pause_ms = w->pause_ms == 0 ? WINDS_PAUSE_MS : w->pause_ms * 2;
        if (w->pause_ms > WINDS_PAUSE_MAX_MS)
            w->pause_ms = WINDS_PAUSE_MAX_MS;
        w->retry_ms = now + w->pause_ms;
        if (w->st.up)
            log_warn(TE(server_winds_log_failing), f->why);
        w->st.up = 0;
    }
    free(f);
}

int winds_get(void *ctx, int64_t valid, const sbx_windgrid **out)
{
    winds *w = ctx;
    long long now = w->now_ms();
    fetch *f;
    size_t i;
    *out = NULL;
    for (i = 0; i < KEPT; i++)
        if (w->k[i].valid == valid && valid != 0) {
            w->k[i].used_ms = now;
            *out = sbx_windgrid_keep(w->k[i].g);
            return 1;
        }
    if (w->off || valid <= 0 || valid % SBX_WIND_STEP_S != 0 || stopping(w))
        return -1;
    if (w->running)
        return 0;
    if (w->pause_ms > 0 && now < w->retry_ms)
        return -1;
    if (!w->asked) {
        const char *host = strstr(w->url, "://") + 3;
        w->asked = 1;
        log_info(TE(server_winds_log_source), (int)strcspn(host, "/"), host); /* what follows it may hold a key */
        w->w = workers_start(w->l, 1);
    }
    f = w->w != NULL ? calloc(1, sizeof *f) : NULL;
    if (f == NULL)
        return -1;
    f->base.run = fetch_run;
    f->base.done = fetch_done;
    f->w = w;
    f->valid = valid;
    if (workers_try_submit(w->w, &f->base) != 0) { /* no thread: the event loop cannot wait for the source */
        free(f);
        return -1;
    }
    w->running = 1; /* its done() comes from the loop, so later */
    return 0;
}

winds *winds_new(loop *l, const winds_config *c)
{
    const char *url = c->url != NULL && c->url[0] != '\0' ? c->url : WINDS_URL_DEFAULT;
    winds *w = calloc(1, sizeof *w);
    if (w == NULL)
        return NULL;
    mutex_init(&w->mu);
    w->l = l;
    w->now_ms = c->now_ms != NULL ? c->now_ms : loop_now_ms;
    w->timeout_s = c->timeout_s > 0 ? c->timeout_s : 120;
    w->st.up = 1;
    if (strcmp(url, "off") == 0) {
        w->off = 1;
        return w;
    }
    if (winds_url_problem(url) != NULL) {
        winds_free(w);
        return NULL;
    }
    memcpy(w->url, url, strlen(url) + 1u);
    if (c->dir != NULL && strlen(c->dir) < sizeof w->dir)
        memcpy(w->dir, c->dir, strlen(c->dir) + 1u);
    child_setup();
    if (c->curl != NULL && strlen(c->curl) < sizeof w->curl)
        memcpy(w->curl, c->curl, strlen(c->curl) + 1u);
    else if (child_find("curl", w->curl, sizeof w->curl) != 0)
        w->curl[0] = '\0';
    return w;
}

void winds_get_stats(const winds *w, winds_stats *out) { *out = w->st; }

int winds_threads_wait_ms(winds *w, long long now_ms, int max_ms)
{
    return w != NULL ? workers_wait_ms(w->w, now_ms, max_ms) : max_ms;
}

void winds_threads_tick(winds *w, long long now_ms)
{
    if (w != NULL)
        workers_tick(w->w, now_ms);
}

void winds_threads_rest(winds *w)
{
    if (w != NULL)
        workers_rest(w->w);
}

void winds_metrics_cb(void *ctx, buf *out)
{
    const winds *w = ctx;
    if (w->off)
        return;
    prom_gauge1(out, "openfsd_winds_source_up", TE(server_winds_log_metric_source_up), w->st.up);
    prom_head(out, "openfsd_winds_forecasts_total", "counter", TE(server_winds_log_metric_forecasts));
    prom_u64(out, "openfsd_winds_forecasts_total", "result=\"fetched\"", w->st.fetched);
    prom_u64(out, "openfsd_winds_forecasts_total", "result=\"disk\"", w->st.from_disk);
    prom_u64(out, "openfsd_winds_forecasts_total", "result=\"failed\"", w->st.failed);
    prom_counter1(out, "openfsd_winds_bytes_total", TE(server_winds_log_metric_bytes), w->st.bytes);
}

void winds_stop(winds *w)
{
    workers *k;
    if (w == NULL)
        return;
    mutex_lock(&w->mu);
    w->stopping = 1;
    mutex_unlock(&w->mu);
    k = w->w;
    w->w = NULL;
    if (k != NULL)
        workers_stop(k); /* runs fetch_done */
}

void winds_free(winds *w)
{
    size_t i;
    if (w == NULL)
        return;
    winds_stop(w);
    for (i = 0; i < KEPT; i++)
        sbx_windgrid_drop(w->k[i].g);
    mutex_destroy(&w->mu);
    free(w);
}

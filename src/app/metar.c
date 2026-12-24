/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Weather reports: the cache, the limits on the source, and curl. See
 * metar.h. */
#include "app/metar.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/metrics.h"
#include "net/child.h"
#include "net/workers.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */

#define FETCHERS 4u /* as v1.0's NUM_METAR_WORKERS */
#define URL_MAX 512u
/* More than can be in use at once, so that a station is never forgotten
 * before its time: METAR_BURST + METAR_PER_MIN a minute for METAR_REPORT_MS. */
#define STATIONS 512u
#define STRING_(x) #x
#define STRING(x) STRING_(x)

typedef struct waiter waiter;
struct waiter {
    fsd_metar_done done;
    void *ud;
    waiter *next;
};

typedef struct {
    char station[5];     /* "": free */
    int fetching;        /* waiters get the answer; else, until until_ms, text is it */
    long long until_ms;
    waiter *waiters;
    char text[METAR_TEXT_MAX + 1u]; /* "": no report */
} entry;

struct metar {
    char url[URL_MAX];
    char curl[1024];     /* "": missing */
    int off;
    int timeout_s;
    long long (*now_ms)(void);
    workers *w;          /* the fetchers; NULL: no fetches (any more) */
    entry tab[STATIONS];
    unsigned running;    /* fetches */
    double tokens;       /* METAR_PER_MIN, METAR_BURST */
    long long tokens_ms;
    unsigned fails;      /* in a row */
    long long pause_ms, retry_ms;
    log_limit ll;
    metar_stats st;
    mutex_t mu;
    int stopping;        /* mu: read by the fetchers */
};

enum { R_OK, R_UNKNOWN, R_FAILED };

typedef struct {
    job base;
    metar *m;
    entry *e;
    char station[5];
    char url[URL_MAX];
    /* the result */
    int result;
    int busy;            /* the source said that it is asked too often */
    int odd;             /* the source works, but not for this station */
    char text[METAR_TEXT_MAX + 1u];
    char why[96];
} fetch;

/* ---- the url and the answer --------------------------------------------------- */

const char *metar_url_problem(const char *url)
{
    const char *host, *path, *at, *p;
    if (strncmp(url, "https://", 8) == 0)
        host = url + 8;
    else if (strncmp(url, "http://", 7) == 0)
        host = url + 7;
    else
        return "it must begin with https:// (or http://)";
    if (strlen(url) >= URL_MAX)
        return "it is too long";
    for (p = url; *p; p++)
        if (*p < 0x21 || *p > 0x7e || *p == '"' || *p == '\\')
            return "it has a character that a URL cannot have";
    path = strchr(host, '/');
    at = strstr(url, METAR_PLACEHOLDER);
    if (at == NULL || strstr(at + 1, METAR_PLACEHOLDER) != NULL)
        return "it must have " METAR_PLACEHOLDER " in it once";
    if (path == NULL || path == host || at < path)
        return METAR_PLACEHOLDER " must come after the host name";
    if (memchr(host, '@', (size_t)(path - host)) != NULL)
        return "it must not have a user name or password in it";
    return NULL;
}

/* url with the station (checked: 4 characters) in it. The result is
 * shorter than url. */
static void build_url(const char *url, const char *station, char *out)
{
    const char *at = strstr(url, METAR_PLACEHOLDER);
    size_t n = (size_t)(at - url);
    memcpy(out, url, n);
    memcpy(out + n, station, 4);
    at += sizeof METAR_PLACEHOLDER - 1u;
    memcpy(out + n + 4u, at, strlen(at) + 1u);
}

/* One line, with single spaces between its words and nothing but printable
 * ASCII without colons (FSD's field separator), cut at a word to fit. */
static void clean_line(slice line, char *out)
{
    size_t i, n = 0, word = 0; /* word: where the last whole word ends */
    for (i = 0; i < line.n; i++) {
        unsigned char c = (unsigned char)line.p[i];
        int space = c <= 0x20 || c >= 0x7f || c == ':';
        if (space) {
            word = n;
            continue;
        }
        if (n > 0 && word == n) {
            if (n + 1u >= METAR_TEXT_MAX)
                break;
            out[n++] = ' ';
        }
        if (n >= METAR_TEXT_MAX) {
            n = word;
            break;
        }
        out[n++] = (char)c;
    }
    out[n] = '\0';
}

static const char *skip_word(const char *p, const char *word)
{
    size_t n = strlen(word);
    return strncmp(p, word, n) == 0 && p[n] == ' ' ? p + n + 1u : p;
}

int metar_parse(slice body, const char *station, char *out)
{
    size_t at = 0;
    while (at < body.n) {
        const char *nl = memchr(body.p + at, '\n', body.n - at);
        size_t end = nl ? (size_t)(nl - body.p) : body.n;
        const char *p;
        int i;
        clean_line(slice_make(body.p + at, end - at), out);
        at = end + 1u;
        p = skip_word(skip_word(skip_word(out, "METAR"), "SPECI"), "COR");
        if (strncmp(p, station, 4) != 0 || p[4] != ' ')
            continue;
        /* the time of the observation: 231230Z */
        for (i = 5; i < 11 && p[i] >= '0' && p[i] <= '9'; i++)
            ;
        if (i < 11 || p[11] != 'Z' || (p[12] != ' ' && p[12] != '\0'))
            continue;
        memmove(out, p, strlen(p) + 1u);
        return 0;
    }
    out[0] = '\0';
    return -1;
}

/* ---- a fetch (fetcher thread) --------------------------------------------------- */

static int stopping(void *ud)
{
    metar *m = ud;
    int s;
    mutex_lock(&m->mu);
    s = m->stopping;
    mutex_unlock(&m->mu);
    return s;
}

static const char *curl_problem(int code)
{
    switch (code) {
    case CHILD_ESTART: return "curl could not be started";
    case CHILD_ETIME:
    case 28: return "no answer in time";
    case CHILD_ESIZE:
    case 63: return "the answer is too long";
    case CHILD_ESTOP: return "the server is stopping";
    case CHILD_ECRASH: return "curl crashed";
    case 5:
    case 6: return "the host name could not be resolved";
    case 7: return "the connection was refused";
    case 35:
    case 58:
    case 60: return "the TLS connection failed";
    default: return NULL;
    }
}

/* Does a redirect lead to the same url with a slash after it? That is how a
 * web server (the default source's) says that it has no such file. */
static int only_slash_added(const char *url, slice to)
{
    size_t n = strlen(url);
    return to.n == n + 1u && memcmp(to.p, url, n) == 0 && to.p[n] == '/';
}

/* out: the answer's body, and on a line of its own after it the HTTP status,
 * a space and where a redirect leads. */
static void judge(fetch *f, int code, const buf *out)
{
    size_t n = out->len;
    int status = 0, missing = 0;
    const char *why;
    while (n > 0 && out->p[n - 1u] != '\n')
        n--;
    if (n > 0 && out->len - n >= 3u && slice_to_int(slice_make(out->p + n, 3), 100, 599, &status) == 0) {
        if (status >= 300 && status < 400 && out->len - n > 4u)
            missing = only_slash_added(f->url, slice_make(out->p + n + 4u, out->len - n - 4u));
        n--; /* the line end curl put before it */
    }
    if (status != 0 && n > 0 && out->p[n - 1u] == '\r')
        n--; /* which is two characters on Windows */
    f->result = R_FAILED;
    if (status == 404 || missing || (code == 0 && (status == 204 || (status == 200 && n == 0)))) {
        f->result = R_UNKNOWN;
    } else if (status >= 300) {
        f->busy = status == 429;
        f->odd = status >= 400 && status < 500 && status != 401 && status != 403 && status != 408 && !f->busy;
        snprintf(f->why, sizeof f->why, "HTTP status %d", status);
    } else if (code != 0) {
        why = curl_problem(code);
        f->odd = code == 63 || code == CHILD_ESIZE;
        if (why != NULL)
            snprintf(f->why, sizeof f->why, "%s", why);
        else
            snprintf(f->why, sizeof f->why, "curl's exit code is %d", code);
    } else if (status != 200 || metar_parse(slice_make(out->p, n), f->station, f->text) != 0) {
        f->odd = 1;
        snprintf(f->why, sizeof f->why, "the answer has no report in it");
    } else {
        f->result = R_OK;
    }
}

static void fetch_run(job *j)
{
    /* what curl needs to get out through a proxy or with other CAs */
    static const char *const env[] = {"http_proxy", "https_proxy", "HTTPS_PROXY", "all_proxy", "ALL_PROXY", "no_proxy",
                                      "NO_PROXY", "SSL_CERT_FILE", "SSL_CERT_DIR", "CURL_CA_BUNDLE", NULL};
    fetch *f = (fetch *)j;
    metar *m = f->m;
    const char *argv[24];
    size_t n = 0;
    child_spec c;
    buf out, max_time;
    if (stopping(m)) {
        f->result = R_FAILED;
        return;
    }
    buf_init(&max_time, 16);
    buf_put_i64(&max_time, m->timeout_s);
    buf_putc(&max_time, '\0');
    if (max_time.err) {
        f->result = R_FAILED;
        snprintf(f->why, sizeof f->why, "out of memory");
        buf_free(&max_time);
        return;
    }
    argv[n++] = m->curl;
    argv[n++] = "-q"; /* first: no .curlrc */
    argv[n++] = "-sf";
    argv[n++] = "--globoff";
    argv[n++] = "--proto"; /* and redirects are not followed at all */
    argv[n++] = f->url[4] == 's' ? "=https" : "=http";
    argv[n++] = "--connect-timeout";
    argv[n++] = "5";
    argv[n++] = "--max-time";
    argv[n++] = max_time.p;
    argv[n++] = "--max-filesize";
    argv[n++] = STRING(METAR_BODY_MAX);
    argv[n++] = "--user-agent";
    argv[n++] = "openfsd";
    argv[n++] = "--write-out";
    argv[n++] = "\\n%{http_code} %{redirect_url}"; /* curl reads the \n */
    argv[n++] = "--url";
    argv[n++] = f->url;
    argv[n] = NULL;
    memset(&c, 0, sizeof c);
    c.argv = argv;
    c.env = env;
    c.timeout_ms = m->timeout_s * 1000 + 1000; /* curl gives up by itself before that */
    c.stop = stopping;
    c.ud = m;
    buf_init(&out, METAR_BODY_MAX + 2u * URL_MAX); /* the body and that line */
    judge(f, child_run(&c, &out), &out);
    buf_free(&out);
    buf_free(&max_time);
}

/* ---- the cache (loop thread) ------------------------------------------------------ */

static void answer(metar *m, fsd_metar_done done, void *ud, const char *text)
{
    if (text != NULL && text[0]) {
        m->st.with_report++;
        done(ud, text);
    } else {
        m->st.without++;
        done(ud, NULL);
    }
}

static void failed(metar *m, const fetch *f, long long now)
{
    m->st.failed++;
    /* Once the source has given a report, a few strange stations do not mean
     * that it fails: whoever asks for them must not end everyone's weather. */
    if (!f->odd || m->st.ok == 0)
        m->fails++;
    if (f->busy && m->fails < METAR_FAILS)
        m->fails = METAR_FAILS;
    if (m->fails < METAR_FAILS) {
        log_limited(&m->ll, LOG_INFO, now, "metar: no report for %s: %s", f->station, f->why);
        return;
    }
    if (m->st.up)
        log_warn("metar: the source of weather reports is failing (%s): clients get \"no weather profile\" while "
                 "it does; trying again now and then", f->why);
    m->st.up = 0;
    m->pause_ms = m->pause_ms == 0 ? METAR_PAUSE_MS : m->pause_ms * 2;
    if (m->pause_ms > METAR_PAUSE_MAX_MS)
        m->pause_ms = METAR_PAUSE_MAX_MS;
    m->retry_ms = now + m->pause_ms;
}

static void worked(metar *m)
{
    if (!m->st.up)
        log_info("metar: the source of weather reports works again");
    m->st.up = 1;
    m->fails = 0;
    m->pause_ms = 0;
}

static void fetch_done(job *j)
{
    fetch *f = (fetch *)j;
    metar *m = f->m;
    entry *e = f->e;
    waiter *q = e->waiters, *next;
    long long now = m->now_ms();
    m->running--;
    e->waiters = NULL;
    e->fetching = 0;
    memcpy(e->text, f->text, sizeof e->text); /* "" without a report */
    if (stopping(m)) {
        e->until_ms = now;
    } else if (f->result == R_FAILED) {
        e->until_ms = now + METAR_FAIL_MS;
        failed(m, f, now);
    } else if (f->result == R_UNKNOWN) {
        e->until_ms = now + METAR_UNKNOWN_MS;
        m->st.unknown++;
        worked(m);
    } else {
        e->until_ms = now + METAR_REPORT_MS;
        m->st.ok++;
        worked(m);
    }
    free(f);
    for (; q != NULL; q = next) {
        next = q->next;
        answer(m, q->done, q->ud, e->text);
        free(q);
    }
}

/* The station's entry, or one to use for it (station "" or another's whose
 * time is over). NULL if all are in use. */
static entry *find(metar *m, const char *station, long long now)
{
    entry *spare = NULL;
    size_t i;
    for (i = 0; i < STATIONS; i++) {
        entry *e = &m->tab[i];
        if (memcmp(e->station, station, 5) == 0)
            return e;
        if (spare == NULL && !e->fetching && (e->station[0] == '\0' || e->until_ms <= now))
            spare = e;
    }
    return spare;
}

/* May the source be asked now? Takes one fetch out of the budget. */
static int may_fetch(metar *m, long long now)
{
    if (m->w == NULL)
        return 0;
    if (m->fails >= METAR_FAILS && (now < m->retry_ms || m->running > 0))
        return 0;
    m->tokens += (double)(now - m->tokens_ms) * METAR_PER_MIN / 60000.0;
    m->tokens_ms = now;
    if (m->tokens > METAR_BURST)
        m->tokens = METAR_BURST;
    if (m->tokens < 1.0)
        return 0;
    m->tokens -= 1.0;
    return 1;
}

static int wait_for(entry *e, fsd_metar_done done, void *ud)
{
    waiter *q = malloc(sizeof *q);
    if (q == NULL)
        return -1;
    q->done = done;
    q->ud = ud;
    q->next = e->waiters;
    e->waiters = q;
    return 0;
}

/* 0, or -1 if not even that is possible. */
static int start_fetch(metar *m, entry *e, const char *station)
{
    fetch *f = calloc(1, sizeof *f);
    if (f == NULL)
        return -1;
    f->base.run = fetch_run;
    f->base.done = fetch_done;
    f->m = m;
    f->e = e;
    memcpy(f->station, station, 5);
    build_url(m->url, station, f->url);
    memcpy(e->station, station, 5);
    e->fetching = 1;
    m->running++;
    m->st.started++;
    workers_submit(m->w, &f->base);
    return 0;
}

void metar_lookup(void *ctx, const char *station, fsd_metar_done done, void *ud)
{
    metar *m = ctx;
    long long now = m->now_ms();
    char st[5];
    entry *e;
    size_t i;
    /* Exactly four letters or digits: nothing else gets into the url. */
    for (i = 0; i < 4; i++) {
        char c = station[i];
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
            break;
        st[i] = c;
    }
    if (i < 4 || station[4] != '\0') {
        answer(m, done, ud, NULL);
        return;
    }
    st[4] = '\0';
    e = find(m, st, now);
    if (e == NULL) {
        answer(m, done, ud, NULL);
    } else if (memcmp(e->station, st, 5) == 0 && e->fetching) {
        if (wait_for(e, done, ud) != 0)
            answer(m, done, ud, NULL);
    } else if (memcmp(e->station, st, 5) == 0 && now < e->until_ms) {
        answer(m, done, ud, e->text);
    } else if (!may_fetch(m, now) || wait_for(e, done, ud) != 0) {
        answer(m, done, ud, NULL);
    } else if (start_fetch(m, e, st) != 0) {
        free(e->waiters);
        e->waiters = NULL;
        answer(m, done, ud, NULL);
    }
}

/* ---- life -------------------------------------------------------------------------- */

metar *metar_new(loop *l, const metar_config *c)
{
    const char *url = c->url != NULL && c->url[0] ? c->url : METAR_URL_DEFAULT;
    metar *m = calloc(1, sizeof *m);
    if (m == NULL)
        return NULL;
    mutex_init(&m->mu);
    m->now_ms = c->now_ms != NULL ? c->now_ms : loop_now_ms;
    m->timeout_s = c->timeout_s > 0 ? c->timeout_s : 10;
    m->tokens = METAR_BURST;
    m->tokens_ms = m->now_ms();
    if (strcmp(url, "off") == 0) {
        m->off = 1;
        log_info("metar: weather reports are off");
        return m;
    }
    if (metar_url_problem(url) != NULL) {
        metar_free(m);
        return NULL;
    }
    child_setup();
    memcpy(m->url, url, strlen(url) + 1u);
    if (c->curl != NULL ? strlen(c->curl) >= sizeof m->curl : child_find("curl", m->curl, sizeof m->curl) != 0) {
        m->curl[0] = '\0';
        log_warn("metar: curl was not found, so there are no weather reports: clients that ask get \"no weather "
                 "profile\". Install curl and restart, or set OPENFSD_METAR_URL=off");
        return m;
    }
    if (c->curl != NULL)
        memcpy(m->curl, c->curl, strlen(c->curl) + 1u);
    m->w = workers_start(l, FETCHERS);
    if (m->w == NULL) {
        metar_free(m);
        return NULL;
    }
    m->st.up = 1;
    {
        /* the host only: what follows it may hold a key */
        const char *host = strstr(m->url, "://") + 3;
        log_info("metar: weather reports come from %.*s", (int)strcspn(host, "/"), host);
    }
    return m;
}

void metar_get_stats(const metar *m, metar_stats *out) { *out = m->st; }

void metar_metrics_cb(void *ctx, buf *out)
{
    const metar *m = ctx;
    if (m->off)
        return;
    prom_gauge1(out, "openfsd_metar_source_up",
                "0 while weather reports cannot be fetched: curl is missing or the last fetches failed.", m->st.up);
    prom_head(out, "openfsd_metar_fetches_total", "counter", "Weather reports asked of the source.");
    prom_u64(out, "openfsd_metar_fetches_total", "result=\"ok\"", m->st.ok);
    prom_u64(out, "openfsd_metar_fetches_total", "result=\"unknown\"", m->st.unknown);
    prom_u64(out, "openfsd_metar_fetches_total", "result=\"failed\"", m->st.failed);
    prom_head(out, "openfsd_metar_requests_total", "counter", "Clients' weather requests answered.");
    prom_u64(out, "openfsd_metar_requests_total", "result=\"report\"", m->st.with_report);
    prom_u64(out, "openfsd_metar_requests_total", "result=\"none\"", m->st.without);
}

void metar_stop(metar *m)
{
    workers *w;
    if (m == NULL || m->w == NULL)
        return;
    mutex_lock(&m->mu);
    m->stopping = 1;
    mutex_unlock(&m->mu);
    w = m->w;
    m->w = NULL;
    workers_stop(w); /* runs fetch_done for every fetch */
}

void metar_free(metar *m)
{
    if (m == NULL)
        return;
    metar_stop(m);
    mutex_destroy(&m->mu);
    free(m);
}

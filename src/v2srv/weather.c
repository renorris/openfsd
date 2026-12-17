/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: weather radar pictures from the operator (docs/v2-server.md#weather-radar).
 *
 * With --v2-weather-dir, the server reads weather.json in that directory
 * every minute: per facility, a PNG of radar reflectivity (one pixel per
 * nautical mile east and south of its top-left corner, transparent where
 * there is no weather) and the time of the radar data. It publishes each
 * picture as shared facility records the server itself writes (writer 0,
 * kind 40): "head" and the PNG's bytes in chunks "c0", "c1", ... Radar
 * displays draw it. A picture older than 30 minutes, or one the manifest
 * no longer names, is withdrawn: no weather is better than old weather.
 *
 * The files are read on a worker; the records are written on the loop
 * thread when the worker is done. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/json.h"
#include "core/log.h"
#include "core/msgpack.h"
#include "v2srv/internal.h"

#define WX_KIND 40u
#define WX_VERSION 1u
#define WX_POLL_MS 60000
#define WX_MAX_AGE_S 1800
#define WX_FUTURE_S 300
#define WX_MANIFEST_MAX 65536u
#define WX_IMAGE_MAX (512u * 1024u)
#define WX_CHUNK 6000u
#define WX_DIM_MAX 4096u

typedef struct {
    char fac[V2S_FACID_MAX + 1];
    double top, left;
    uint32_t width, height;
    long long time_s;
    uint8_t *png;
    size_t len;
    uint32_t sig;
} wx_pic;

struct v2s_wx_job {
    job base;
    v2srv *v; /* NULL once the server has stopped */
    char dir[512];
    wx_pic pic[V2S_WX_MAX];
    size_t n;
    char err[160];
};

static uint32_t fnv1a(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < n; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

/* dir + "/" + name, if it fits. 0, or -1. */
static int path_of(char *out, size_t cap, const char *dir, const char *name)
{
    size_t a = strlen(dir), b = strlen(name);
    if (a + 1u + b + 1u > cap)
        return -1;
    memcpy(out, dir, a);
    out[a] = '/';
    memcpy(out + a + 1u, name, b + 1u);
    return 0;
}

/* The whole file, up to max bytes. */
static uint8_t *read_file(const char *path, size_t max, size_t *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *p;
    size_t n = 0;
    if (f == NULL)
        return NULL;
    p = malloc(max + 1u);
    if (p != NULL) {
        n = fread(p, 1, max + 1u, f);
        if (ferror(f) || n > max) {
            free(p);
            p = NULL;
        }
    }
    fclose(f);
    *len = n;
    return p;
}

static int fac_ok(const char *s)
{
    size_t n = strlen(s), i;
    if (n < 2 || n > V2S_FACID_MAX)
        return 0;
    for (i = 0; i < n; i++)
        if (!((s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9')))
            return 0;
    return 1;
}

/* A file name in the directory: no separators, no "..", ending ".png". */
static int image_name_ok(const char *s)
{
    size_t n = strlen(s), i;
    if (n < 5 || n > 128 || strcmp(s + n - 4, ".png") != 0 || s[0] == '.')
        return 0;
    for (i = 0; i < n; i++)
        if (s[i] == '/' || s[i] == '\\' || s[i] == ':' || (unsigned char)s[i] < 0x20)
            return 0;
    return 1;
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | (uint32_t)p[3];
}

/* A PNG's width and height from its header. 0, or -1 if it is not one. */
static int png_size(const uint8_t *p, size_t n, uint32_t *w, uint32_t *h)
{
    static const uint8_t SIG[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    if (n < 33 || memcmp(p, SIG, 8) != 0 || memcmp(p + 12, "IHDR", 4) != 0)
        return -1;
    *w = be32(p + 16);
    *h = be32(p + 20);
    return *w >= 1 && *w <= WX_DIM_MAX && *h >= 1 && *h <= WX_DIM_MAX ? 0 : -1;
}

static int num(const json_tok *t, int i, const char *key, double lo, double hi, double *out)
{
    int k = json_get(t, i, key);
    if (k < 0 || t[k].kind != JSON_NUMBER || slice_to_double(t[k].raw, out) != 0 || *out < lo || *out > hi)
        return -1;
    return 0;
}

/* Worker: the manifest and its images. */
static void wx_run(job *base)
{
    struct v2s_wx_job *j = (struct v2s_wx_job *)base;
    char path[700];
    uint8_t *m;
    size_t len, i;
    json_tok *t;
    int nt, arr;
    if (path_of(path, sizeof path, j->dir, "weather.json") != 0 || (m = read_file(path, WX_MANIFEST_MAX, &len)) == NULL) {
        snprintf(j->err, sizeof j->err, "cannot read %.100s", path);
        return;
    }
    t = malloc(2048 * sizeof *t);
    nt = t != NULL ? json_parse(slice_make((const char *)m, len), t, 2048) : -1;
    arr = nt > 0 && t[0].kind == JSON_OBJECT ? json_get(t, 0, "facilities") : -1;
    if (arr < 0 || t[arr].kind != JSON_ARRAY) {
        snprintf(j->err, sizeof j->err, "%.100s: not {\"facilities\": [...]}", path);
        free(t);
        free(m);
        return;
    }
    for (i = 0; i < (size_t)t[arr].size && j->n < V2S_WX_MAX; i++) {
        int e = json_at(t, arr, (int)i), k;
        wx_pic *p = &j->pic[j->n];
        char image[160];
        double tm;
        memset(p, 0, sizeof *p);
        if (e < 0 || t[e].kind != JSON_OBJECT || (k = json_get(t, e, "id")) < 0 ||
            json_string(&t[k], p->fac, sizeof p->fac) != 0 || !fac_ok(p->fac) ||
            (k = json_get(t, e, "image")) < 0 || json_string(&t[k], image, sizeof image) != 0 ||
            !image_name_ok(image) || num(t, e, "top", -90.0, 90.0, &p->top) != 0 ||
            num(t, e, "left", -180.0, 180.0, &p->left) != 0 || num(t, e, "time", 0.0, 1e11, &tm) != 0) {
            snprintf(j->err, sizeof j->err, "weather.json: facility %u is malformed", (unsigned)i);
            continue;
        }
        p->time_s = (long long)tm;
        if (path_of(path, sizeof path, j->dir, image) != 0 || (p->png = read_file(path, WX_IMAGE_MAX, &p->len)) == NULL ||
            png_size(p->png, p->len, &p->width, &p->height) != 0) {
            snprintf(j->err, sizeof j->err, "%.100s: not a PNG of at most %u KiB and %ux%u", path,
                     WX_IMAGE_MAX / 1024u, WX_DIM_MAX, WX_DIM_MAX);
            free(p->png);
            p->png = NULL;
            continue;
        }
        p->sig = fnv1a(p->png, p->len);
        j->n++;
    }
    free(t);
    free(m);
}

/* "c0", "c1", ... */
static void key_of(char *out, size_t cap, uint32_t chunk)
{
    char d[12];
    size_t n = 0, i;
    do {
        d[n++] = (char)('0' + chunk % 10u);
        chunk /= 10u;
    } while (chunk > 0 && n < sizeof d);
    if (n + 2u > cap) {
        out[0] = '\0';
        return;
    }
    out[0] = 'c';
    for (i = 0; i < n; i++)
        out[1u + i] = d[n - 1u - i];
    out[1u + n] = '\0';
}

static void head_value(buf *b, const wx_pic *p, uint32_t nchunks)
{
    mp_array(b, 8);
    mp_uint(b, WX_VERSION);
    mp_f64(b, p->top);
    mp_f64(b, p->left);
    mp_uint(b, p->width);
    mp_uint(b, p->height);
    mp_uint(b, p->len);
    mp_uint(b, p->sig);
    mp_uint(b, nchunks);
}

static uint32_t chunks_of(size_t len) { return (uint32_t)((len + WX_CHUNK - 1u) / WX_CHUNK); }

/* Has what we published been kept as it was? */
static int intact(v2srv *v, const struct v2s_wx_pub *w)
{
    slice val;
    uint64_t writer;
    uint32_t i;
    char key[16];
    buf b;
    int same;
    if (v2s_facdata_peek(v, w->fac, WX_KIND, "head", &writer, &val) != 0 || writer != 0)
        return 0;
    buf_init(&b, 128);
    {
        wx_pic p;
        memset(&p, 0, sizeof p);
        p.top = w->top;
        p.left = w->left;
        p.width = w->width;
        p.height = w->height;
        p.len = w->len;
        p.sig = w->sig;
        head_value(&b, &p, w->nchunks);
    }
    same = !b.err && b.len == val.n && memcmp(b.p, val.p, b.len) == 0;
    buf_free(&b);
    for (i = 0; same && i < w->nchunks; i++) {
        key_of(key, sizeof key, i);
        same = v2s_facdata_peek(v, w->fac, WX_KIND, key, &writer, &val) == 0 && writer == 0;
    }
    return same;
}

static void withdraw(v2srv *v, struct v2s_wx_pub *w)
{
    uint32_t i;
    char key[16];
    v2s_facdata_server_del(v, w->fac, WX_KIND, "head");
    for (i = 0; i < w->nchunks; i++) {
        key_of(key, sizeof key, i);
        v2s_facdata_server_del(v, w->fac, WX_KIND, key);
    }
    log_info("v2 weather: %s withdrawn", w->fac);
    *w = v->wx_pub[--v->nwx_pub];
}

static int publish(v2srv *v, const wx_pic *p, uint32_t had)
{
    uint32_t n = chunks_of(p->len), i;
    char key[16];
    buf b;
    int rc = 0;
    buf_init(&b, WX_CHUNK + 64u);
    for (i = 0; rc == 0 && i < n; i++) {
        size_t at = (size_t)i * WX_CHUNK, len = p->len - at < WX_CHUNK ? p->len - at : WX_CHUNK;
        buf_reset(&b);
        mp_array(&b, 3);
        mp_uint(&b, WX_VERSION);
        mp_uint(&b, p->sig);
        mp_bin(&b, p->png + at, len);
        key_of(key, sizeof key, i);
        rc = b.err ? -1 : v2s_facdata_server_put(v, p->fac, WX_KIND, key, slice_make(b.p, b.len));
    }
    if (rc == 0) {
        buf_reset(&b);
        head_value(&b, p, n);
        rc = b.err ? -1 : v2s_facdata_server_put(v, p->fac, WX_KIND, "head", slice_make(b.p, b.len));
    }
    for (i = n; i < had; i++) { /* a smaller picture: the old tail goes */
        key_of(key, sizeof key, i);
        v2s_facdata_server_del(v, p->fac, WX_KIND, key);
    }
    buf_free(&b);
    return rc;
}

/* Loop thread: publish what changed, withdraw what went or got old. */
static void wx_done(job *base)
{
    struct v2s_wx_job *j = (struct v2s_wx_job *)base;
    v2srv *v = j->v;
    size_t i, k;
    if (v != NULL) {
        long long now_s = v2s_unix_ms(v) / 1000;
        v->wx_job = NULL;
        if (j->err[0] && strcmp(j->err, v->wx_err) != 0)
            log_warn("v2 weather: %s", j->err);
        memcpy(v->wx_err, j->err, sizeof v->wx_err);
        for (k = 0; k < v->nwx_pub;) {
            int keep = 0;
            for (i = 0; i < j->n && !keep; i++)
                keep = strcmp(j->pic[i].fac, v->wx_pub[k].fac) == 0 && now_s - j->pic[i].time_s <= WX_MAX_AGE_S &&
                       j->pic[i].time_s - now_s <= WX_FUTURE_S;
            if (keep)
                k++;
            else
                withdraw(v, &v->wx_pub[k]);
        }
        for (i = 0; i < j->n; i++) {
            const wx_pic *p = &j->pic[i];
            struct v2s_wx_pub *w = NULL;
            if (now_s - p->time_s > WX_MAX_AGE_S || p->time_s - now_s > WX_FUTURE_S)
                continue;
            for (k = 0; k < v->nwx_pub && w == NULL; k++)
                if (strcmp(v->wx_pub[k].fac, p->fac) == 0)
                    w = &v->wx_pub[k];
            if (w != NULL && w->sig == p->sig && w->len == p->len && w->top == p->top && w->left == p->left &&
                intact(v, w))
                continue;
            if (w == NULL) {
                if (v->nwx_pub == V2S_WX_MAX)
                    continue;
                w = &v->wx_pub[v->nwx_pub++];
                memset(w, 0, sizeof *w);
                memcpy(w->fac, p->fac, sizeof w->fac);
            }
            if (publish(v, p, w->nchunks) != 0) {
                log_warn("v2 weather: %s could not be published (facility record limits)", p->fac);
                w->nchunks = chunks_of(p->len);
                withdraw(v, w);
                continue;
            }
            w->top = p->top;
            w->left = p->left;
            w->width = p->width;
            w->height = p->height;
            w->len = p->len;
            w->sig = p->sig;
            w->nchunks = chunks_of(p->len);
        }
    }
    for (i = 0; i < j->n; i++)
        free(j->pic[i].png);
    free(j);
}

void v2s_weather_tick(v2srv *v)
{
    struct v2s_wx_job *j;
    long long now = v2s_wall_ms(v);
    if (v->cfg.weather_dir == NULL || !v->cfg.weather_dir[0] || v->wx_job != NULL || now < v->wx_next_ms)
        return;
    v->wx_next_ms = now + (v->cfg.weather_poll_ms ? (long long)v->cfg.weather_poll_ms : WX_POLL_MS);
    if ((j = calloc(1, sizeof *j)) == NULL)
        return;
    j->base.run = wx_run;
    j->base.done = wx_done;
    j->v = v;
    if (strlen(v->cfg.weather_dir) >= sizeof j->dir) {
        log_warn("v2 weather: directory name too long");
        free(j);
        return;
    }
    memcpy(j->dir, v->cfg.weather_dir, strlen(v->cfg.weather_dir) + 1u);
    v->wx_job = j;
    if (v->w) {
        workers_submit(v->w, &j->base);
    } else {
        wx_run(&j->base);
        wx_done(&j->base);
    }
}

void v2s_weather_stop(v2srv *v)
{
    if (v->wx_job != NULL)
        v->wx_job->v = NULL; /* its done() only frees it */
    v->wx_job = NULL;
}

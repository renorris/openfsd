/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* nas engine: the facility data from the server (nas_config.cache_dir).
 *
 * A server with facility data (V2_CAP_FACILITY_FILES) lists its files in a
 * manifest (docs/protocol-v2.md "Facility data files"); the engine copies
 * them into its cache directory over a connection that does not log in
 * (FILE_REQUEST / FILE_DATA), checks each against its SHA-256 and renames
 * it into place, then reads the cache as its data directory. The files it
 * needs to start (the top-level files, ARTCCs/ and SafetyLogic/) come
 * first, and HTTP requests wait for them; the rest follow, and a request
 * for one not here yet moves it to the front and waits for it. The
 * manifest is fetched again every few minutes; files that changed are
 * copied again, and when the engine's own files (the top-level ones,
 * ARTCCs/, SafetyLogic/) changed it reads them again (nas_reload_data):
 * clients get the new documents with their new dates, and a session goes
 * on with its position in the new data, or, if that position is gone, on
 * the old data until it ends.
 *
 * The cache's index (.openfsd-index) lists the files here: hash, size,
 * the time the engine first saw that version (what the documents' dates
 * are raised to, so every engine on a network dates a file alike within a
 * fetch), and path. */
#include "nas/internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/thread.h"
#include "crypto/crypto.h"
#include "net/fs.h"

#define INDEX_NAME ".openfsd-index"
#define RESYNC_US 300000000ull       /* the manifest again */
#define RETRY_US 15000000ull         /* after a failure */
#define STALL_US 60000000ull         /* no answer this long: start over */
#define REQ_LEN (256u * 1024u)
#define PATH_MAX_ 160

enum { SY_IDLE, SY_CONNECT, SY_MANIFEST, SY_FILES };
enum { F_WANT, F_LOCAL, F_FAILED };

typedef struct {
    char path[PATH_MAX_];
    uint64_t size;
    uint8_t hash[32];
    long long seen_s;
    uint8_t state, prio;
} sy_file;

struct nas_sync {
    v2c *c;
    v2c *dead;                  /* stopped, freed at the next poll (not inside its own event) */
    int phase;
    int ready;                  /* the data is loaded */
    int changed;                /* a file the engine reads changed since */
    int later;                  /* read again when the session ends */
    int failed;                 /* loading it failed: requests get 503 */
    uint64_t next_at, last_progress;
    uint32_t req_id;
    /* the manifest being fetched */
    buf m;
    uint8_t root[32];
    uint64_t msize;
    /* the server's files (the last manifest), then what is here */
    sy_file *f;
    size_t nf;
    sy_file *have;
    size_t nhave;
    /* the file being fetched */
    long cur;
    FILE *part;
    uint64_t off, req_end;
    sha256_ctx sha;
    /* requests waiting */
    http_req **held;
    size_t nheld, capheld;
    char err[200];
};

static int hexv(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static int unhex32(const char *s, uint8_t out[32])
{
    int i;
    for (i = 0; i < 32; i++) {
        int a = hexv(s[2 * i]), b = hexv(s[2 * i + 1]);
        if (a < 0 || b < 0)
            return -1;
        out[i] = (uint8_t)(a * 16 + b);
    }
    return 0;
}

static void hex32(const uint8_t h[32], char out[65])
{
    static const char d[] = "0123456789abcdef";
    int i;
    for (i = 0; i < 32; i++) {
        out[2 * i] = d[h[i] >> 4];
        out[2 * i + 1] = d[h[i] & 15];
    }
    out[64] = '\0';
}

/* A path from the manifest is relative, of safe parts only. */
static int path_ok(const char *p)
{
    const char *s = p;
    if (p[0] == '\0' || p[0] == '/' || strlen(p) >= PATH_MAX_)
        return 0;
    for (; *s; s++)
        if (!((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '_' ||
              *s == '-' || *s == '.' || *s == '/' || *s == ' '))
            return 0;
    return strstr(p, "..") == NULL && strstr(p, "//") == NULL && p[strlen(p) - 1u] != '/';
}

/* The files the engine needs to start. */
static int core_file(const char *p)
{
    return strchr(p, '/') == NULL || strncmp(p, "ARTCCs/", 7) == 0 || strncmp(p, "SafetyLogic/", 12) == 0;
}

/* "<hash> <size> <path>" lines (the index adds the time seen). */
static size_t parse_lines(const char *p, size_t n, int with_time, sy_file **out)
{
    sy_file *v = NULL;
    size_t nv = 0, cap = 0, i = 0;
    *out = NULL;
    while (i < n) {
        size_t e = i, k;
        char line[PATH_MAX_ + 128];
        const char *x;
        const char *end;
        sy_file f;
        while (e < n && p[e] != '\n')
            e++;
        k = e - i < sizeof line - 1u ? e - i : 0u;
        memcpy(line, p + i, k);
        line[k] = '\0';
        i = e + 1u;
        memset(&f, 0, sizeof f);
        if (k < 68 || unhex32(line, f.hash) != 0 || line[64] != ' ')
            goto invalid;
        x = line + 65;
        end = strchr(x, ' ');
        if (end == NULL || slice_to_u64(slice_make(x, (size_t)(end - x)), 10, &f.size) != 0)
            goto invalid;
        x = end + 1;
        if (with_time) {
            int64_t seen;
            end = strchr(x, ' ');
            if (end == NULL || slice_to_i64(slice_make(x, (size_t)(end - x)), &seen) != 0)
                goto invalid;
            f.seen_s = seen;
            x = end + 1;
        }
        if (strlen(line) != k || !path_ok(x))
            goto invalid;
        memcpy(f.path, x, strlen(x) + 1u);
        if (nv == cap) {
            sy_file *q = realloc(v, (cap ? cap * 2u : 64u) * sizeof *v);
            if (q == NULL)
                goto invalid;
            v = q;
            cap = cap ? cap * 2u : 64u;
        }
        v[nv++] = f;
    }
    *out = v;
    return nv;
invalid:
    free(v);
    return 0;
}

static const sy_file *find(const sy_file *v, size_t n, const char *path)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (strcmp(v[i].path, path) == 0)
            return &v[i];
    return NULL;
}

static void cache_path(const nas *e, const char *rel, char *out, size_t cap)
{
    nas_cat(out, cap, e->cfg.cache_dir, "/", rel, (const char *)NULL);
}

static void index_load(nas *e)
{
    nas_sync *s = e->sync;
    char path[1024];
    buf b;
    size_t i, k = 0;
    cache_path(e, INDEX_NAME, path, sizeof path);
    buf_init(&b, 16u << 20);
    if (nas_read_file(path, &b) == 0 && !b.err)
        s->nhave = parse_lines(b.p, b.len, 1, &s->have);
    buf_free(&b);
    /* only what is still there, at its size */
    for (i = 0; i < s->nhave; i++) {
        FILE *f;
        long long sz = -1;
        cache_path(e, s->have[i].path, path, sizeof path);
        if ((f = fopen(path, "rb")) != NULL) {
            if (fseek(f, 0, SEEK_END) == 0)
                sz = ftell(f);
            fclose(f);
        }
        if (sz >= 0 && (uint64_t)sz == s->have[i].size)
            s->have[k++] = s->have[i];
    }
    s->nhave = k;
}

static int index_save(nas *e)
{
    nas_sync *s = e->sync;
    char path[1024], tmp[1040], hx[65], num[24];
    buf b;
    size_t i;
    FILE *f;
    int ok;
    buf_init(&b, 16u << 20);
    for (i = 0; i < s->nhave; i++) {
        hex32(s->have[i].hash, hx);
        buf_puts(&b, hx);
        buf_putc(&b, ' ');
        (void)nas_dec(num, sizeof num, (long long)s->have[i].size, 0);
        buf_puts(&b, num);
        buf_putc(&b, ' ');
        (void)nas_dec(num, sizeof num, s->have[i].seen_s, 0);
        buf_puts(&b, num);
        buf_putc(&b, ' ');
        buf_puts(&b, s->have[i].path);
        buf_putc(&b, '\n');
    }
    cache_path(e, INDEX_NAME, path, sizeof path);
    nas_cat(tmp, sizeof tmp, path, ".part", (const char *)NULL);
    if (b.err || (f = fopen(tmp, "wb")) == NULL) {
        buf_free(&b);
        return -1;
    }
    ok = fwrite(b.p, 1, b.len, f) == b.len;
    ok = (fclose(f) == 0) && ok;
    buf_free(&b);
    return ok && file_replace(tmp, path) == 0 ? 0 : -1;
}

static void have_put(nas_sync *s, const sy_file *f)
{
    size_t i;
    for (i = 0; i < s->nhave; i++)
        if (strcmp(s->have[i].path, f->path) == 0) {
            s->have[i] = *f;
            return;
        }
    {
        sy_file *q = realloc(s->have, (s->nhave + 1u) * sizeof *q);
        if (q == NULL)
            return;
        s->have = q;
        s->have[s->nhave++] = *f;
    }
}

/* Directories on the way to a file. */
static int make_dirs(const nas *e, const char *rel)
{
    char path[1024];
    size_t i, base = strlen(e->cfg.cache_dir) + 1u;
    cache_path(e, rel, path, sizeof path);
    for (i = base; path[i]; i++)
        if (path[i] == '/') {
            path[i] = '\0';
            if (fs_mkdir(path) != 0)
                return -1;
            path[i] = '/';
        }
    return 0;
}

/* ---- held requests ----------------------------------------------------------------------- */

static void hold(nas_sync *s, http_req *r)
{
    if (s->nheld == s->capheld) {
        size_t nc = s->capheld ? s->capheld * 2u : 8u;
        http_req **q = realloc(s->held, nc * sizeof *q);
        if (q == NULL) {
            http_respond(r, 503, "text/plain", NULL, "busy", 4);
            return;
        }
        s->held = q;
        s->capheld = nc;
    }
    s->held[s->nheld++] = r;
}

/* Every waiting request again (each waits again if it must). */
static void release(nas *e)
{
    nas_sync *s = e->sync;
    http_req **v = s->held;
    size_t n = s->nheld, i;
    if (n == 0)
        return;
    s->held = NULL;
    s->nheld = s->capheld = 0;
    for (i = 0; i < n; i++)
        nas_http_handler(e, v[i]);
    free(v);
}

int nas_sync_hold(nas *e, http_req *r)
{
    nas_sync *s = e->sync;
    if (s == NULL || s->ready)
        return 0;
    if (s->failed) {
        static const char msg[] = "The facility data could not be loaded.";
        http_respond(r, 503, "text/plain", NULL, msg, sizeof msg - 1u);
        return 1;
    }
    hold(s, r);
    return 1;
}

int nas_sync_want(nas *e, const char *rel, http_req *r)
{
    nas_sync *s = e->sync;
    size_t i;
    const sy_file *h;
    if (s == NULL)
        return 0;
    for (i = 0; i < s->nf; i++) {
        sy_file *f = &s->f[i];
        if (strcmp(f->path, rel) != 0)
            continue;
        if (f->state != F_WANT)
            return 0;
        /* a stale copy here is served until the new one comes */
        if ((h = find(s->have, s->nhave, rel)) != NULL && h->size > 0)
            return 0;
        f->prio = 1;
        hold(s, r);
        return 1;
    }
    return 0;
}

/* A withdrawn file can still be on disk. Only indexed copies are live. */
int nas_sync_has(const nas *e, const char *rel)
{
    const nas_sync *s = e->sync;
    return s == NULL || find(s->have, s->nhave, rel) != NULL;
}

long long nas_sync_time(const nas *e, const char *rel)
{
    const nas_sync *s = e->sync;
    const sy_file *f;
    if (s == NULL)
        return 0;
    if ((f = find(s->have, s->nhave, rel)) != NULL)
        return f->seen_s;
    return 0;
}

/* ---- the connection ------------------------------------------------------------------------ */

static void close_conn(nas *e, uint64_t next)
{
    nas_sync *s = e->sync;
    if (s->part != NULL) {
        char path[1024], tmp[1040];
        fclose(s->part);
        s->part = NULL;
        if (s->cur >= 0) {
            cache_path(e, s->f[s->cur].path, path, sizeof path);
            nas_cat(tmp, sizeof tmp, path, ".part", (const char *)NULL);
            (void)remove(tmp);
        }
    }
    s->cur = -1;
    if (s->c != NULL) {
        v2c_stop(s->c, e->now);
        if (s->dead != NULL)
            nas_v2c_release(e, s->dead);
        s->dead = s->c;
        s->c = NULL;
    }
    s->phase = SY_IDLE;
    s->next_at = next;
}

static void request(nas *e, const uint8_t *hash, uint64_t off, uint64_t len)
{
    nas_sync *s = e->sync;
    static const uint8_t zero[32];
    v2_msg m;
    v2_msg_init(&m, V2_MSG_FILE_REQUEST);
    m.u.file_request.req_id = ++s->req_id;
    m.u.file_request.hash = slice_make((const char *)(hash ? hash : zero), 32);
    m.u.file_request.offset = off;
    m.u.file_request.length = (uint32_t)(len < REQ_LEN ? len : REQ_LEN);
    if (m.u.file_request.length == 0)
        m.u.file_request.length = 1;
    s->req_end = off + m.u.file_request.length;
    (void)v2c_send(s->c, &m);
}

/* The ARTCCs the cache has, comma-separated. */
static void artcc_list(const nas_sync *s, char *list, size_t cap)
{
    size_t i, n = 0;
    list[0] = '\0';
    for (i = 0; i < s->nhave; i++) {
        const char *p = s->have[i].path;
        size_t k = strlen(p);
        if (strncmp(p, "ARTCCs/", 7) != 0 || strchr(p + 7, '/') != NULL || k < 13 || strcmp(p + k - 5, ".json") != 0 ||
            k - 12 > NAS_ID_MAX || n + (k - 12) + 2u >= cap)
            continue;
        if (n)
            list[n++] = ',';
        memcpy(list + n, p + 7, k - 12);
        n += k - 12;
        list[n] = '\0';
    }
}

static void load(nas *e)
{
    nas_sync *s = e->sync;
    char list[2048];
    if (s->ready || s->failed)
        return;
    artcc_list(s, list, sizeof list);
    if (nas_load_data(e, e->cfg.artccs ? e->cfg.artccs : list, s->err, sizeof s->err) != 0) {
        log_error("nas: the server's facility data: %s", s->err);
        s->failed = 1;
    } else {
        s->ready = 1;
        log_info("nas: facility data from the server (%lu files in %s)", (unsigned long)s->nhave, e->cfg.cache_dir);
    }
    release(e);
}

/* Files the engine reads changed on the server: read them again, so the
 * client is served the new documents (with their new dates and serials)
 * and the engine works on them, as when the network's data changes. */
static void reload(nas *e)
{
    nas_sync *s = e->sync;
    char list[2048], err[200];
    int later = 0;
    artcc_list(s, list, sizeof list);
    s->changed = 0;
    s->later = 0;
    if (nas_reload_data(e, e->cfg.artccs ? e->cfg.artccs : list, &later, err, sizeof err) != 0) {
        log_warn("nas: the server's new facility data: %s (the engine keeps the data it has)", err);
    } else if (later) {
        log_info("nas: the server's facility data changed; the session's position is not in it, so it applies "
                 "when the session ends");
        s->later = 1;
    } else {
        log_info("nas: the server's facility data changed: read again");
    }
}

void nas_sync_session_ended(nas *e)
{
    if (e->sync != NULL && e->sync->ready && e->sync->later)
        reload(e);
}

/* The next file to fetch (-1: none): what a request waits for, then the
 * files needed to start, then the rest. */
static long next_file(nas_sync *s)
{
    size_t i;
    int pass;
    for (pass = 0; pass < 3; pass++)
        for (i = 0; i < s->nf; i++)
            if (s->f[i].state == F_WANT &&
                (pass == 0 ? s->f[i].prio : pass == 1 ? core_file(s->f[i].path) : 1))
                return (long)i;
    return -1;
}

static int core_here(const nas_sync *s)
{
    size_t i;
    for (i = 0; i < s->nf; i++)
        if (core_file(s->f[i].path) && s->f[i].state == F_WANT)
            return 0;
    return 1;
}

static void next_step(nas *e)
{
    nas_sync *s = e->sync;
    char path[1024], tmp[1040];
    long k;
    if (!s->ready && core_here(s))
        load(e);
    if ((k = next_file(s)) < 0) {
        log_info("nas: facility data up to date (%lu files)", (unsigned long)s->nf);
        if (s->ready && s->changed)
            reload(e);
        close_conn(e, e->now + (e->cfg.sync_ms ? (uint64_t)e->cfg.sync_ms * 1000u : RESYNC_US));
        release(e);
        return;
    }
    s->cur = k;
    if (make_dirs(e, s->f[k].path) != 0) {
        log_warn("nas: cannot make the directories for %s in %s", s->f[k].path, e->cfg.cache_dir);
        s->f[k].state = F_FAILED;
        next_step(e);
        return;
    }
    cache_path(e, s->f[k].path, path, sizeof path);
    nas_cat(tmp, sizeof tmp, path, ".part", (const char *)NULL);
    if ((s->part = fopen(tmp, "wb")) == NULL) {
        log_warn("nas: cannot write %s", tmp);
        s->f[k].state = F_FAILED;
        next_step(e);
        return;
    }
    s->off = 0;
    sha256_init(&s->sha);
    if (s->f[k].size == 0) {
        uint8_t h[32];
        sha256_final(&s->sha, h);
        fclose(s->part);
        s->part = NULL;
        if (memcmp(h, s->f[k].hash, 32) == 0 && file_replace(tmp, path) == 0) {
            s->f[k].state = F_LOCAL;
            s->changed |= s->ready && core_file(s->f[k].path);
            have_put(s, &s->f[k]);
            (void)index_save(e);
        } else {
            s->f[k].state = F_FAILED;
        }
        s->cur = -1;
        next_step(e);
        return;
    }
    request(e, s->f[k].hash, 0, s->f[k].size);
    s->phase = SY_FILES;
}

static void manifest_done(nas *e)
{
    nas_sync *s = e->sync;
    sy_file *v;
    size_t n, i, kept = 0;
    uint8_t hash[32];
    long long now_s = nas_unix_s(e);
    static const char head[] = "openfsd-facility-files 1\n";
    sha256(s->m.p, s->m.len, hash);
    if (s->m.err || s->m.len != s->msize || memcmp(hash, s->root, 32) != 0 ||
        s->m.len < sizeof head - 1u || memcmp(s->m.p, head, sizeof head - 1u) != 0) {
        log_warn("nas: the server's file list is not one this engine reads");
        close_conn(e, e->now + RETRY_US);
        return;
    }
    n = parse_lines(s->m.p + (sizeof head - 1u), s->m.len - (sizeof head - 1u), 0, &v);
    if (n == 0) {
        log_warn("nas: empty or invalid facility file list");
        close_conn(e, e->now + RETRY_US);
        return;
    }
    /* Withdrawals count as changes, even when no file needs downloading.
     * The cache may share a directory with unrelated files. Leave the bytes
     * alone and stop serving or loading any unlisted path. */
    for (i = 0; i < s->nhave; i++) {
        if (find(v, n, s->have[i].path) != NULL)
            s->have[kept++] = s->have[i];
        else
            s->changed |= s->ready && core_file(s->have[i].path);
    }
    if (kept != s->nhave) {
        s->nhave = kept;
        (void)index_save(e);
    }
    for (i = 0; i < n; i++) {
        const sy_file *h = find(s->have, s->nhave, v[i].path);
        const sy_file *old = find(s->f, s->nf, v[i].path);
        if (h != NULL && memcmp(h->hash, v[i].hash, 32) == 0 && h->size == v[i].size) {
            v[i].state = F_LOCAL;
            v[i].seen_s = h->seen_s;
        } else {
            v[i].state = F_WANT;
            v[i].seen_s = old != NULL && memcmp(old->hash, v[i].hash, 32) == 0 ? old->seen_s : now_s;
            v[i].prio = old != NULL ? old->prio : 0;
        }
    }
    free(s->f);
    s->f = v;
    s->nf = n;
    next_step(e);
}

static void on_file_data(nas *e, const v2_file_data *d)
{
    nas_sync *s = e->sync;
    if (d->req_id != s->req_id)
        return; /* an answer to a request given up */
    s->last_progress = e->now;
    if (s->phase == SY_MANIFEST) {
        if (d->flags & V2_FILE_NOT_FOUND) {
            close_conn(e, e->now + RETRY_US);
            return;
        }
        if (d->offset != s->m.len) {
            close_conn(e, e->now + RETRY_US);
            return;
        }
        if (s->m.len == 0) {
            memcpy(s->root, d->hash.p, 32);
            s->msize = d->size;
        } else if (memcmp(s->root, d->hash.p, 32) != 0) {
            close_conn(e, e->now + RETRY_US); /* it changed: from the start */
            return;
        }
        buf_put(&s->m, d->data.p, d->data.n);
        if (s->m.err) {
            log_warn("nas: the server's file list is too large");
            close_conn(e, e->now + RETRY_US);
            return;
        }
        if (s->m.len >= s->msize) {
            manifest_done(e);
            return;
        }
        if (s->m.len >= s->req_end)
            request(e, s->root, s->m.len, s->msize - s->m.len);
        return;
    }
    if (s->phase != SY_FILES || s->cur < 0 || s->part == NULL)
        return;
    {
        sy_file *f = &s->f[s->cur];
        char path[1024], tmp[1040];
        if ((d->flags & V2_FILE_NOT_FOUND) || d->offset != s->off || d->size != f->size) {
            /* the server's copy changed: the list again */
            log_info("nas: %s changed on the server", f->path);
            close_conn(e, e->now + 1u);
            return;
        }
        if (d->data.n && fwrite(d->data.p, 1, d->data.n, s->part) != d->data.n) {
            log_warn("nas: cannot write %s in %s", f->path, e->cfg.cache_dir);
            close_conn(e, e->now + RETRY_US);
            return;
        }
        sha256_update(&s->sha, d->data.p, d->data.n);
        s->off += d->data.n;
        if (s->off < f->size) {
            if (s->off >= s->req_end)
                request(e, f->hash, s->off, f->size - s->off);
            return;
        }
        {
            uint8_t h[32];
            int ok;
            sha256_final(&s->sha, h);
            ok = fclose(s->part) == 0;
            s->part = NULL;
            cache_path(e, f->path, path, sizeof path);
            nas_cat(tmp, sizeof tmp, path, ".part", (const char *)NULL);
            if (!ok || memcmp(h, f->hash, 32) != 0 || file_replace(tmp, path) != 0) {
                log_warn("nas: %s: the copy does not match the server's list", f->path);
                (void)remove(tmp);
                f->state = F_FAILED;
            } else {
                f->state = F_LOCAL;
                s->changed |= s->ready && core_file(f->path);
                have_put(s, f);
                (void)index_save(e);
            }
            s->cur = -1;
            if (f->prio)
                release(e);
            next_step(e);
        }
    }
}

static void on_event(void *ud, v2c *c, const v2c_event *ev)
{
    nas *e = ud;
    nas_sync *s = e->sync;
    if (s == NULL || s->c == NULL || c != s->c)
        return;
    if (ev->type == V2C_EV_MESSAGE && ev->msg->type == V2_MSG_SERVER_INFO) {
        if (!(ev->msg->u.server_info.caps & V2_CAP_FACILITY_FILES)) {
            nas_cat(s->err, sizeof s->err, "the server has no facility data", (const char *)NULL);
            log_warn("nas: %s (its operator places it in the server's facility directory)", s->err);
            close_conn(e, e->now + RETRY_US * 4u);
            if (!s->ready && s->nhave > 0)
                load(e); /* what an earlier copy left */
            return;
        }
        /* from the start (a reconnect too) */
        if (s->part != NULL) {
            fclose(s->part);
            s->part = NULL;
        }
        s->cur = -1;
        buf_reset(&s->m);
        s->phase = SY_MANIFEST;
        s->last_progress = e->now;
        request(e, NULL, 0, REQ_LEN);
    } else if (ev->type == V2C_EV_MESSAGE && ev->msg->type == V2_MSG_FILE_DATA) {
        on_file_data(e, &ev->msg->u.file_data);
    } else if (ev->type == V2C_EV_MESSAGE && ev->msg->type == V2_MSG_ERROR) {
        log_warn("nas: the server refused a file request (%.*s)", (int)ev->msg->u.error.message.n,
                 ev->msg->u.error.message.p);
        close_conn(e, e->now + RETRY_US);
    }
}

static int connect_now(nas *e)
{
    nas_sync *s = e->sync;
    v2c_config cc;
    v2c_config_defaults(&cc);
    memcpy(cc.servers, e->cfg.servers, sizeof cc.servers);
    cc.nservers = e->cfg.nservers;
    cc.no_login = 1;
    cc.client_name = "openfsd-nas";
    cc.caps = V2_CAP_FACILITY_FILES;
    cc.tp = e->cfg.tp;
    cc.random = e->cfg.random;
    cc.random_ud = e->cfg.random_ud;
    cc.on_event = on_event;
    cc.ud = e;
    if ((s->c = v2c_new(&cc, e->now)) == NULL)
        return -1;
    if (e->cfg.v2c_created)
        e->cfg.v2c_created(e->cfg.ud, s->c);
    if (v2c_start(s->c, e->now) != 0) {
        nas_v2c_release(e, s->c);
        s->c = NULL;
        return -1;
    }
    s->phase = SY_CONNECT;
    s->last_progress = e->now;
    return 0;
}

/* ---- life ------------------------------------------------------------------------------------ */

int nas_sync_start(nas *e, char *err, size_t cap)
{
    nas_sync *s;
    if (e->cfg.nservers == 0) {
        nas_cat(err, cap, "no server to copy the facility data from", (const char *)NULL);
        return -1;
    }
    if (fs_mkdir(e->cfg.cache_dir) != 0) {
        nas_cat(err, cap, "cannot make ", e->cfg.cache_dir, (const char *)NULL);
        return -1;
    }
    if ((s = calloc(1, sizeof *s)) == NULL)
        return -1;
    e->sync = s;
    s->cur = -1;
    buf_init(&s->m, 32u << 20);
    index_load(e);
    /* an earlier copy: start on it, and bring it up to date */
    {
        size_t i, artccs = 0, nav = 0;
        for (i = 0; i < s->nhave; i++) {
            artccs += strncmp(s->have[i].path, "ARTCCs/", 7) == 0;
            nav += strcmp(s->have[i].path, "NavData.dat") == 0;
        }
        if (artccs > 0 && nav > 0) {
            if ((s->f = malloc(s->nhave * sizeof *s->f)) != NULL) {
                memcpy(s->f, s->have, s->nhave * sizeof *s->f);
                s->nf = s->nhave;
                for (i = 0; i < s->nf; i++)
                    s->f[i].state = F_LOCAL;
            }
            load(e);
            if (s->failed) {
                /* a broken copy: wait for the server's */
                s->failed = 0;
                nas_unload_data(e);
            }
        }
    }
    return 0;
}

int nas_sync_ready(const nas *e) { return e->sync == NULL || e->sync->ready; }

int nas_data_ready(const nas *e) { return nas_sync_ready(e) && e->nartcc > 0; }

uint64_t nas_sync_poll(nas *e, uint64_t now)
{
    nas_sync *s = e->sync;
    if (s == NULL)
        return UINT64_MAX;
    if (s->dead != NULL) {
        nas_v2c_release(e, s->dead);
        s->dead = NULL;
    }
    if (s->phase == SY_IDLE) {
        if (now >= s->next_at && connect_now(e) != 0)
            s->next_at = now + RETRY_US;
        if (s->phase == SY_IDLE)
            return s->next_at;
    }
    if (now - s->last_progress >= STALL_US) {
        log_warn("nas: no answer from the server about its facility data: trying again");
        close_conn(e, now + RETRY_US);
        return s->next_at;
    }
    {
        uint64_t t = s->c != NULL ? v2c_poll(s->c, now) : UINT64_MAX, stall = s->last_progress + STALL_US;
        if (s->dead != NULL)
            return now; /* free it next */
        return t < stall ? t : stall;
    }
}

void nas_sync_free(nas *e)
{
    nas_sync *s = e->sync;
    size_t i;
    if (s == NULL)
        return;
    close_conn(e, 0);
    if (s->dead != NULL) {
        nas_v2c_release(e, s->dead);
        s->dead = NULL;
    }
    for (i = 0; i < s->nheld; i++)
        http_respond(s->held[i], 503, "text/plain", NULL, "stopping", 8);
    free(s->held);
    buf_free(&s->m);
    free(s->f);
    free(s->have);
    free(s);
    e->sync = NULL;
}

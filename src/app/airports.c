/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* X-Plane's airports for the sweatbox: see airports.h. */
#include "app/airports.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "airports_licence.h" /* generated: third_party/xplane-airports/COPYING */
#include "app/curl.h"
#include "core/log.h"
#include "core/metrics.h"
#include "crypto/crypto.h"
#include "net/child.h"
#include "net/fs.h"
#include "sweatbox/aptpack.h"
#include "core/thread.h" /* after the socket headers (winsock2.h before windows.h) */
#include "text/server.h"

#define URL_MAX 512u
#define PATH_LEN 1100u
#define ID_MAX 15u
#define FETCH_MAX_MS (6 * 3600 * 1000) /* of one run of curl; what has arrived by then stays */

/* What this version wants, and before it what older versions did: such a file is in use until the new one is there. */
static const airports_pin PINS[] = {
    {"airports-1.bin", "Global Airports of X-Plane 12.4.4-r2", "2026-09-02",
     "https://github.com/renorris/openfsd/releases/download/airports-1/airports-1.bin", 101673457,
     "be4ccd8099e6b6337bae658ee71202d4eea9cf5c92618051420c07efb48024d0"},
};

typedef struct list list;
struct list {                    /* all airports, for whoever asks */
    aptdat_index *x;
    unsigned holds, version;
    long long free_ms;           /* nobody holds it: how long it stays */
    list *next;
};

typedef struct {
    char id[ID_MAX + 1u];        /* "": free */
    int ready;                   /* the job is done: rc and the text */
    int rc;
    char *text;
    size_t len;
    long long drop_ms;
} wanted;

struct airports {
    loop *l;
    workers *w;
    store *db;
    long long (*now_ms)(void);
    int mode, own_file;
    char dir[1000], file[1000], url[URL_MAX], curl[1024];
    const airports_pin *pins;
    size_t npins;
    airports_record rec;
    int reading_record;
    unsigned record_no;          /* another one: another number */
    long long record_ms;         /* when it was read */

    /* the file in use */
    const airports_pin *have;    /* NULL: none of ours is there */
    int good;                    /* own_file: it is a pack */
    fs_id id;                    /* own_file: the one that was looked at */
    fs_id bad_id;                /* own_file: could not be read, whatever its beginning says */
    char title[APTPACK_TITLE_MAX + 1u], date[APTPACK_DATE_MAX + 1u];
    unsigned long count;
    unsigned version;            /* another file: another number */
    int looking;
    long long look_ms;

    /* fetching it, and deleting it */
    workers *dl;                 /* one thread, while something is fetched */
    int fetching, deleting, sweep; /* sweep: files other than `have` are to go */
    int checked;                 /* the file was looked at again, and has the right checksum */
    int broken;                  /* and still it cannot be read: nothing better can be fetched */
    int why;
    unsigned why_mb;
    long long pause_ms, retry_ms;
    mutex_t mu;                  /* for the thread that fetches: */
    int stopping, cancel;
    unsigned long long arrived;

    /* reading it */
    list *lists;
    int listing;
    long long list_again_ms;
    wanted want[AIRPORTS_TEXTS];
    unsigned reading;            /* jobs that have the file open */

    unsigned long long fetched, failed, bytes;
};

/* ---- settings ------------------------------------------------------------------ */

int airports_mode(const char *v)
{
    if (v == NULL || v[0] == '\0' || strcmp(v, "ask") == 0)
        return AIRPORTS_ASK;
    if (strcmp(v, AIRPORTS_ACCEPT) == 0)
        return AIRPORTS_ACCEPTED;
    return strcmp(v, "off") == 0 ? AIRPORTS_NEVER : -1;
}

static size_t host_of(const char *url, const char **host)
{
    *host = strstr(url, "://") + 3;
    return strcspn(*host, "/?#");
}

const char *airports_url_problem(const char *url)
{
    static const char *const own[] = {"localhost", "127.0.0.1", "[::1]"};
    const char *host, *p;
    size_t n, i;
    int plain = strncmp(url, "http://", 7) == 0;
    if (!plain && strncmp(url, "https://", 8) != 0)
        return TE(server_airports_log_url_scheme);
    if (strlen(url) >= URL_MAX)
        return TE(server_metar_log_url_too_long);
    for (p = url; *p; p++)
        if (*p < 0x21 || *p > 0x7e || *p == '"' || *p == '\\')
            return TE(server_metar_log_url_bad_character);
    n = host_of(url, &host);
    if (n == 0 || host[n] != '/')
        return TE(server_airports_log_url_no_file);
    if (memchr(host, '@', n) != NULL)
        return TE(server_metar_log_url_password);
    for (i = 0; plain && i < sizeof own / sizeof own[0]; i++) {
        size_t k = strlen(own[i]);
        if (strncmp(host, own[i], k) == 0 && (host[k] == '/' || host[k] == ':'))
            return NULL;
    }
    return plain ? TE(server_airports_log_url_scheme) : NULL;
}

slice airports_licence(void) { return slice_make((const char *)AIRPORTS_COPYING, AIRPORTS_COPYING_LEN); }

/* ---- the record ------------------------------------------------------------------ */

static void record_parse(const char *s, airports_record *r)
{
    slice rest = slice_cstr(s);
    airports_record v;
    int64_t at;
    size_t n;
    memset(r, 0, sizeof *r);
    memset(&v, 0, sizeof v);
    if (slice_has_prefix(rest, "gpl-2.0 accepted "))
        v.accepted = 1;
    else if (!slice_has_prefix(rest, "gpl-2.0 withdrawn "))
        return;
    rest = slice_drop(rest, v.accepted ? 17u : 18u);
    for (n = 0; n < rest.n && rest.p[n] != ' '; n++) {
    }
    if (slice_to_int(slice_make(rest.p, n), 0, 2147483647, &v.cid) != 0 || slice_to_i64(slice_drop(rest, n + 1u), &at) != 0 ||
        at <= 0)
        return;
    v.at = at;
    *r = v;
}

/* key: AIRPORTS_KEY or AIRPORTS_KEY_SETTING. 0, or -1: it cannot be read. Without a value there is no record. */
static int record_read(store *db, const char *key, airports_record *r)
{
    char v[96] = "";
    int rc = store_config_get(db, key, v, sizeof v);
    if (rc != 0 && rc != STORE_NOT_FOUND)
        return -1;
    record_parse(rc == 0 ? v : "", r);
    return 0;
}

static int record_put(store *db, const char *key, int accept, int cid, long long now, airports_record *out)
{
    store_audit a;
    char v[96];
    snprintf(v, sizeof v, "gpl-2.0 %s %d %lld", accept ? "accepted" : "withdrawn", cid, now);
    if (store_config_set(db, key, v) != 0)
        return -1;
    memset(&a, 0, sizeof a);
    a.at = now;
    a.actor_cid = cid;
    snprintf(a.action, sizeof a.action, "%s", accept ? "airports.accept" : "airports.remove");
    snprintf(a.target, sizeof a.target, "%s", AIRPORTS_LICENCE);
    (void)store_audit_append(db, &a); /* the record is what counts */
    out->accepted = accept;
    out->cid = cid;
    out->at = now;
    return 0;
}

int airports_setting(const airports *a) { return a->mode; }
int airports_own_file(const airports *a) { return a->own_file; }

int airports_record_write(store *db, int accept, int cid, long long now, airports_record *out)
{
    if (accept && record_read(db, AIRPORTS_KEY, out) == 0 && out->accepted)
        return 0;
    return record_put(db, AIRPORTS_KEY, accept, cid, now, out);
}

/* ---- the file, on any thread --------------------------------------------------- */

typedef struct {
    FILE *f;
    aptpack p;
    aptpack_about about;
    char *texts;
} packfile;

/* n bytes from there on, malloc'd. */
static char *bytes_at(FILE *f, uint64_t off, size_t n, int *why)
{
    char *b = NULL;
    *why = AIRPORTS_WHY_BAD_FILE;
    if (off > APTPACK_MAX)
        return NULL;
    if (fseek(f, (long)off, SEEK_SET) != 0 || (b = malloc(n > 0 ? n : 1u)) == NULL) {
        *why = AIRPORTS_WHY_NO_FILE;
        return NULL;
    }
    if (fread(b, 1, n, f) == n)
        return b;
    if (ferror(f))
        *why = AIRPORTS_WHY_NO_FILE;
    free(b);
    return NULL;
}

static void pack_close(packfile *k)
{
    if (k->f != NULL)
        fclose(k->f);
    free(k->texts);
    memset(k, 0, sizeof *k);
}

/* 0, or AIRPORTS_WHY_NO_FILE or _BAD_FILE. */
static int pack_open(packfile *k, const char *path)
{
    char *first;
    fs_id id;
    int ok, why;
    memset(k, 0, sizeof *k);
    if (fs_identify(path, &id) != 0 || (k->f = fopen(path, "rb")) == NULL)
        return AIRPORTS_WHY_NO_FILE;
    first = bytes_at(k->f, 0, APTPACK_HEAD, &why);
    ok = first != NULL && aptpack_open(slice_make(first, APTPACK_HEAD), id.size, &k->p) == 0;
    free(first);
    if (ok) {
        k->texts = bytes_at(k->f, APTPACK_HEAD, aptpack_texts_len(&k->p), &why);
        ok = k->texts != NULL && aptpack_texts(&k->p, slice_make(k->texts, aptpack_texts_len(&k->p)), &k->about) == 0;
    }
    if (!ok)
        pack_close(k);
    return ok ? 0 : why;
}

static void path_of(const airports *a, const char *name, const char *more, char out[PATH_LEN])
{
    snprintf(out, PATH_LEN, "%s/%s%s", a->dir, name, more);
}

/* ---- fetching -------------------------------------------------------------------- */

typedef struct {
    job base;
    airports *a;
    const airports_pin *pin;
    char url[URL_MAX];
    long long poll_ms;
    /* the result */
    int why, code;               /* code: curl's */
    int there;                   /* it was on the disk already */
    unsigned need_mb;
    unsigned long long bytes;    /* came over the network */
    aptpack p;
} fetch;

static int stopping(airports *a)
{
    int s;
    mutex_lock(&a->mu);
    s = a->stopping || a->cancel;
    mutex_unlock(&a->mu);
    return s;
}

static void arrived(airports *a, unsigned long long n)
{
    mutex_lock(&a->mu);
    a->arrived = n;
    mutex_unlock(&a->mu);
}

/* While curl runs. */
static int fetch_stop(void *ud)
{
    fetch *f = ud;
    long long now = loop_now_ms();
    if (now >= f->poll_ms) {
        char part[PATH_LEN];
        fs_id id;
        f->poll_ms = now + 500;
        path_of(f->a, f->pin->name, ".part", part);
        (void)fs_identify(part, &id);
        arrived(f->a, id.size);
        if (id.size > f->pin->size)
            return 1; /* never more than it can be */
    }
    return stopping(f->a);
}

/* Is it the right file? 1, 0, or -1: it cannot be read, or nobody waits for the answer any more. */
static int right(airports *a, const char *path, const airports_pin *pin)
{
    enum { STEP = 65536 };
    unsigned char sum[32];
    char hex[64];
    unsigned long long n = 0;
    char *b = malloc(STEP);
    FILE *f = fopen(path, "rb");
    sha256_ctx c;
    size_t k = 0;
    int ok = f != NULL && b != NULL, stop = 0;
    sha256_init(&c);
    while (ok && !(stop = stopping(a)) && (k = fread(b, 1, STEP, f)) > 0) {
        sha256_update(&c, b, k);
        n += k;
    }
    ok = ok && !stop && ferror(f) == 0;
    if (f != NULL)
        fclose(f);
    free(b);
    sha256_final(&c, sum);
    if (!ok)
        return -1;
    hex_encode(sum, sizeof sum, hex);
    return n == pin->size && strlen(pin->sha256) == sizeof hex && memcmp(hex, pin->sha256, sizeof hex) == 0;
}

static int run_curl(fetch *f, const char *part, int from_start)
{
    const char *argv[40];
    char most[32];
    size_t k = 0;
    int plain = f->url[4] != 's', code;
    child_spec c;
    buf out;
    snprintf(most, sizeof most, "%llu", f->pin->size);
    argv[k++] = f->a->curl;
    argv[k++] = "-q"; /* first: no .curlrc */
    argv[k++] = "-sf";
    argv[k++] = "--globoff";
    argv[k++] = "--proto";
    argv[k++] = plain ? "=http" : "=https";
    if (!plain) { /* a release's files are elsewhere, and GitHub says where */
        argv[k++] = "-L";
        argv[k++] = "--proto-redir";
        argv[k++] = "=https";
        argv[k++] = "--max-redirs";
        argv[k++] = "5";
    }
    argv[k++] = "--connect-timeout";
    argv[k++] = "20";
    argv[k++] = "--speed-limit"; /* it may take long, but not for ever: given up after a minute of less than this */
    argv[k++] = "1000";
    argv[k++] = "--speed-time";
    argv[k++] = "60";
    argv[k++] = "--max-filesize";
    argv[k++] = most;
    if (!from_start) {
        argv[k++] = "-C"; /* go on where it broke off */
        argv[k++] = "-";
    }
    argv[k++] = "-o";
    argv[k++] = part;
    argv[k++] = "--url";
    argv[k++] = f->url;
    argv[k] = NULL;
    memset(&c, 0, sizeof c);
    c.argv = argv;
    c.env = curl_env;
    c.timeout_ms = FETCH_MAX_MS;
    c.stop = fetch_stop;
    c.ud = f;
    buf_init(&out, 4096);
    code = child_run(&c, &out);
    buf_free(&out);
    return code;
}

/* The part is all there and right: it gets its name. */
static int put_in_place(fetch *f, const char *part, const char *path)
{
    packfile k;
    FILE *p = fopen(part, "rb+");
    int ok = p != NULL && file_sync(p) == 0;
    if (p != NULL)
        ok = fclose(p) == 0 && ok;
    if (!ok)
        return AIRPORTS_WHY_WRITE;
    if (pack_open(&k, part) != 0)
        return AIRPORTS_WHY_READ; /* the pin is of something that this version cannot read */
    f->p = k.p;
    pack_close(&k);
    if (file_replace(part, path) != 0)
        return AIRPORTS_WHY_WRITE;
    (void)fs_sync_dir(f->a->dir);
    return 0;
}

static int fetch_it(fetch *f)
{
    char part[PATH_LEN], path[PATH_LEN];
    unsigned long long room, before;
    fs_id id;
    int ok, again;
    path_of(f->a, f->pin->name, "", path);
    path_of(f->a, f->pin->name, ".part", part);
    if (fs_mkdir(f->a->dir) != 0)
        return AIRPORTS_WHY_WRITE;
    /* somebody put it there, or it is one that could not be read */
    if (fs_identify(path, &id) == 0) {
        packfile k;
        ok = right(f->a, path, f->pin);
        if (ok < 0)
            return AIRPORTS_WHY_READ;
        if (ok && pack_open(&k, path) == 0) {
            f->p = k.p;
            f->there = 1;
            pack_close(&k);
            return 0;
        }
        (void)remove(path);
    }
    if (f->a->curl[0] == '\0')
        return AIRPORTS_WHY_NO_CURL;
    (void)fs_identify(part, &id); /* not there: 0 bytes */
    if (id.size > f->pin->size) {
        (void)remove(part);
        id.size = 0;
    }
    before = id.size;
    arrived(f->a, before);
    f->need_mb = (unsigned)((f->pin->size - before + AIRPORTS_SPARE_BYTES + 999999u) / 1000000u);
    if (fs_free_bytes(f->a->dir, &room) == 0 && room < f->pin->size - before + AIRPORTS_SPARE_BYTES)
        return AIRPORTS_WHY_SPACE;
    for (again = 0; before < f->pin->size; again = 1) {
        f->code = run_curl(f, part, again);
        (void)fs_identify(part, &id);
        f->bytes += id.size > before ? id.size - before : 0;
        if (f->code == 33 && !again) { /* this source cannot go on in the middle: from the start */
            (void)remove(part);
            before = 0;
            continue;
        }
        if (id.size > f->pin->size) {
            (void)remove(part);
            return AIRPORTS_WHY_CHECKSUM;
        }
        if (f->code == 22)
            return AIRPORTS_WHY_NOT_THERE;
        if (f->code == 23)
            return AIRPORTS_WHY_WRITE;
        if (f->code != 0)
            return AIRPORTS_WHY_CONNECTION;
        break;
    }
    arrived(f->a, id.size);
    ok = right(f->a, part, f->pin);
    if (ok < 0)
        return stopping(f->a) ? AIRPORTS_WHY_CONNECTION : AIRPORTS_WHY_READ;
    if (!ok) {
        (void)remove(part);
        return AIRPORTS_WHY_CHECKSUM;
    }
    return put_in_place(f, part, path);
}

static void fetch_run(job *j)
{
    fetch *f = (fetch *)j;
    f->why = fetch_it(f);
}

static void in_use(airports *a, const aptpack *p)
{
    a->count = p->airports;
    a->broken = 0;
    a->version++;
}

/* The next try is later each time, but soon after one that brought something. */
static void pause_after(airports *a, int why, int progress, long long now)
{
    a->pause_ms = a->pause_ms == 0 || progress ? AIRPORTS_PAUSE_MS : a->pause_ms * 2;
    if (why == AIRPORTS_WHY_CHECKSUM && a->pause_ms < AIRPORTS_PAUSE_WRONG_MS)
        a->pause_ms = AIRPORTS_PAUSE_WRONG_MS;
    if (a->pause_ms > AIRPORTS_PAUSE_MAX_MS)
        a->pause_ms = AIRPORTS_PAUSE_MAX_MS;
    a->retry_ms = now + a->pause_ms;
}

static int allowed(const airports *a);

static void fetch_done(job *j)
{
    fetch *f = (fetch *)j;
    airports *a = f->a;
    a->fetching = 0; /* its thread goes with the next tick */
    a->bytes += f->bytes;
    if (f->why == 0 && !allowed(a)) {
        a->sweep = 1; /* the licence was taken back while the file was put in its place */
    } else if (f->why == 0) {
        a->have = f->pin;
        snprintf(a->title, sizeof a->title, "%s", f->pin->title);
        snprintf(a->date, sizeof a->date, "%s", f->pin->date);
        in_use(a, &f->p);
        a->sweep = 1; /* what is older */
        a->checked = f->there;
        a->why = 0;
        a->pause_ms = 0;
        a->fetched += !f->there;
        log_info(TE(server_airports_log_ready), f->pin->title, a->count);
    } else if (!stopping(a)) {
        char why[256];
        airports_info i;
        a->why = f->why;
        a->why_mb = f->need_mb;
        a->failed++;
        pause_after(a, f->why, f->bytes > 1000000u, a->now_ms());
        memset(&i, 0, sizeof i);
        i.why = f->why;
        i.why_mb = f->need_mb;
        airports_why(&i, TEXT_ENGLISH, why, sizeof why);
        if (f->code != 0)
            log_warn(TE(server_airports_log_failed_curl), (int)(a->pause_ms / 60000), why, f->code);
        else
            log_warn(TE(server_airports_log_failed), (int)(a->pause_ms / 60000), why);
    }
    free(f);
}

static int allowed(const airports *a)
{
    return a->mode == AIRPORTS_ACCEPTED || (a->mode == AIRPORTS_ASK && a->rec.accepted);
}

static int to_fetch(const airports *a)
{
    return !a->stopping && !a->own_file && a->npins > 0 && allowed(a) && a->have != &a->pins[0];
}

static void fetch_start(airports *a)
{
    fetch *f = calloc(1, sizeof *f);
    const char *host;
    size_t n;
    if (f != NULL && a->dl == NULL)
        a->dl = workers_start(a->l, 1);
    if (f == NULL || a->dl == NULL) {
        free(f);
        a->why = AIRPORTS_WHY_MEMORY;
        pause_after(a, a->why, 0, a->now_ms());
        return;
    }
    f->base.run = fetch_run;
    f->base.done = fetch_done;
    f->a = a;
    f->pin = &a->pins[0];
    snprintf(f->url, sizeof f->url, "%s", a->url[0] != '\0' ? a->url : f->pin->url);
    n = host_of(f->url, &host);
    mutex_lock(&a->mu);
    a->arrived = 0;
    a->cancel = 0;
    mutex_unlock(&a->mu);
    a->fetching = 1;
    log_info(TE(server_airports_log_fetching), f->pin->title, (int)n, host, (unsigned long)((f->pin->size + 500000u) / 1000000u));
    workers_submit(a->dl, &f->base);
}

/* ---- deleting -------------------------------------------------------------------- */

typedef struct {
    job base;
    airports *a;
    char keep[64];               /* "": nothing */
    int gone;
} sweeping;

/* airports-N.bin, or with .part behind it: nothing else in the folder is ours. */
static int ours(const char *name)
{
    size_t n = strspn(name, "abcdefghijklmnopqrstuvwxyz"), k;
    if (strncmp(name, "airports-", 9) != 0 || n != 8u)
        return 0;
    k = strspn(name + 9, "0123456789");
    return k > 0 && (strcmp(name + 9 + k, ".bin") == 0 || strcmp(name + 9 + k, ".bin.part") == 0);
}

static void sweep_one(void *ctx, const char *name)
{
    sweeping *s = ctx;
    char path[PATH_LEN];
    if (!ours(name) || strcmp(name, s->keep) == 0)
        return;
    path_of(s->a, name, "", path);
    if (remove(path) == 0)
        s->gone++;
}

static void sweep_run(job *j)
{
    sweeping *s = (sweeping *)j;
    (void)fs_list_dir(s->a->dir, sweep_one, s);
}

static void sweep_done(job *j)
{
    sweeping *s = (sweeping *)j;
    s->a->deleting = 0;
    if (s->gone > 0 && s->keep[0] == '\0')
        log_info(TE(server_airports_log_removed));
    free(s);
}

static void sweep_start(airports *a)
{
    sweeping *s = calloc(1, sizeof *s);
    a->sweep = 0;
    if (s == NULL)
        return; /* with the next one, or after a start */
    s->base.run = sweep_run;
    s->base.done = sweep_done;
    s->a = a;
    if (a->have != NULL)
        snprintf(s->keep, sizeof s->keep, "%s", a->have->name);
    a->deleting = 1;
    workers_submit(a->w, &s->base);
}

/* ---- the record, on the loop ----------------------------------------------------- */

void airports_set_record(airports *a, const airports_record *r)
{
    int was = allowed(a);
    a->rec = *r;
    a->record_no++;
    a->record_ms = a->now_ms();
    if (allowed(a) == was)
        return;
    a->why = 0;
    a->pause_ms = 0;
    a->retry_ms = 0;
    a->checked = 0;
    if (!was) {
        if (r->cid > 0)
            log_info(TE(server_airports_log_accepted), r->cid);
        return; /* the next tick fetches */
    }
    log_info(TE(server_airports_log_withdrawn), r->cid);
    if (a->own_file)
        return;
    mutex_lock(&a->mu);
    a->cancel = 1;
    mutex_unlock(&a->mu);
    a->have = NULL;
    a->version++;
    a->sweep = 1;
}

typedef struct {
    job base;
    airports *a;
    airports_record r;
    unsigned no;                 /* what counted when it was read */
    int rc;
    int by_setting;              /* write down that the settings accept it, unless that is there already */
} recording;

static void record_run(job *j)
{
    recording *r = (recording *)j;
    airports_record s;
    memset(&s, 0, sizeof s);
    if (r->by_setting) {
        if (record_read(r->a->db, AIRPORTS_KEY_SETTING, &s) == 0 && !s.accepted)
            (void)record_put(r->a->db, AIRPORTS_KEY_SETTING, 1, 0, (long long)time(NULL), &s);
        r->r = s;
        r->rc = s.accepted ? 0 : -1;
    } else
        r->rc = record_read(r->a->db, AIRPORTS_KEY, &r->r);
}

static void record_done(job *j)
{
    recording *r = (recording *)j;
    airports *a = r->a;
    a->reading_record = 0;
    if (r->rc == 0 && !a->stopping && r->no == a->record_no) { /* else somebody decided in the meantime */
        if (r->by_setting)
            a->rec = r->r;
        else
            airports_set_record(a, &r->r);
    }
    free(r);
}

void airports_reload(airports *a)
{
    recording *r;
    if (a == NULL || a->reading_record || a->stopping || a->mode == AIRPORTS_NEVER || (a->mode == AIRPORTS_ACCEPTED && a->rec.at != 0))
        return;
    r = calloc(1, sizeof *r);
    if (r == NULL)
        return;
    r->base.run = record_run;
    r->base.done = record_done;
    r->a = a;
    r->by_setting = a->mode == AIRPORTS_ACCEPTED;
    r->no = a->record_no;
    a->reading_record = 1;
    a->record_ms = a->now_ms();
    workers_submit(a->w, &r->base);
}

void airports_again(airports *a)
{
    a->retry_ms = 0;
    a->look_ms = 0;
}

/* ---- the file that others look after ---------------------------------------------- */

typedef struct {
    job base;
    airports *a;
    fs_id before, id;
    int why;
    aptpack p;
    char title[APTPACK_TITLE_MAX + 1u], date[APTPACK_DATE_MAX + 1u];
} looking;

static int same_file(const fs_id *a, const fs_id *b) { return a->size == b->size && a->mtime == b->mtime && a->ino == b->ino; }

static void look_run(job *j)
{
    looking *k = (looking *)j;
    packfile f;
    if (fs_identify(k->a->file, &k->id) != 0) {
        k->why = AIRPORTS_WHY_NO_FILE;
        return;
    }
    if (same_file(&k->id, &k->before))
        return;
    k->why = pack_open(&f, k->a->file);
    if (k->why != 0)
        return;
    k->p = f.p;
    memcpy(k->title, f.about.title, sizeof k->title);
    memcpy(k->date, f.about.date, sizeof k->date);
    pack_close(&f);
}

static void look_apply(looking *k)
{
    airports *a = k->a;
    a->look_ms = a->now_ms();
    if (k->why == 0 && same_file(&k->id, &k->before))
        return;
    if (k->why == 0 && same_file(&k->id, &a->bad_id))
        k->why = AIRPORTS_WHY_BAD_FILE;
    if (k->why != a->why || !same_file(&k->id, &a->id)) {
        if (k->why == 0)
            log_info(TE(server_airports_log_file), a->file, k->title, (unsigned long)k->p.airports);
        else
            log_warn(TE(server_airports_log_no_file), a->file);
    }
    a->id = k->id;
    a->why = k->why;
    a->good = k->why == 0;
    a->version++;
    if (a->good) {
        a->count = k->p.airports;
        memcpy(a->title, k->title, sizeof a->title);
        memcpy(a->date, k->date, sizeof a->date);
    }
}

static void look_done(job *j)
{
    looking *k = (looking *)j;
    k->a->looking = 0;
    if (!k->a->stopping)
        look_apply(k);
    free(k);
}

static void look_start(airports *a)
{
    looking *k = calloc(1, sizeof *k);
    if (k == NULL)
        return;
    k->base.run = look_run;
    k->base.done = look_done;
    k->a = a;
    if (a->good)
        k->before = a->id;
    a->looking = 1;
    workers_submit(a->w, &k->base);
}

/* Somebody asks: is what we know still so? A store that several servers share does not tell when it changes. */
static void look_again(airports *a)
{
    long long now = a->now_ms();
    if (a->stopping || a->mode == AIRPORTS_NEVER)
        return;
    if (!a->reading_record && now - a->record_ms >= 60000)
        airports_reload(a);
    if (a->own_file && allowed(a) && !a->looking && (a->look_ms == 0 || now - a->look_ms >= AIRPORTS_LOOK_MS))
        look_start(a);
}

/* ---- reading ---------------------------------------------------------------------- */

static int state(const airports *a)
{
    if (a->stopping || !allowed(a))
        return AIRPORTS_OFF;
    if (a->own_file)
        return a->good ? AIRPORTS_READY : a->look_ms == 0 ? AIRPORTS_COMING : AIRPORTS_FAILED;
    if (a->have != NULL)
        return a->broken ? AIRPORTS_FAILED : AIRPORTS_READY;
    return a->fetching || a->why == 0 ? AIRPORTS_COMING : AIRPORTS_FAILED;
}

int airports_state(void *ctx, int *percent)
{
    airports *a = ctx;
    int s;
    look_again(a);
    s = state(a);
    *percent = 0;
    if (s == AIRPORTS_COMING && a->fetching) {
        mutex_lock(&a->mu);
        *percent = (int)(a->arrived * 100u / a->pins[0].size);
        mutex_unlock(&a->mu);
        if (*percent > 99)
            *percent = 99; /* it is checked now */
    } else if (s == AIRPORTS_READY)
        *percent = 100;
    return s;
}

typedef struct {
    job base;
    airports *a;
    unsigned version;
    char path[PATH_LEN];
    int own_file;                /* the path is of a file that somebody else looks after */
    wanted *w;                   /* NULL: the list */
    char id[ID_MAX + 1u];
    /* the result */
    aptdat_index *x;
    char *text;
    size_t len;
    int rc;                      /* 1, -1 no such airport, -2 */
    int damaged;
} reading;

/* What is wrong with a file that could not be read. One that somebody else looks after may be back in a moment, on a network drive for
 * example, and is not damaged because of that. Our own is fetched again. */
static int is_damage(const reading *r, int why) { return why == AIRPORTS_WHY_BAD_FILE || !r->own_file; }

/* A piece of the file, unread. */
static char *piece(packfile *k, const aptpack_piece *w, reading *r)
{
    int why;
    char *b = bytes_at(k->f, w->off, w->packed, &why);
    if (b == NULL)
        r->damaged = is_damage(r, why);
    return b;
}

static void read_run(job *j)
{
    reading *r = (reading *)j;
    packfile k;
    char *packed, *b;
    aptpack_piece w;
    int found, why;
    r->rc = -2;
    if ((why = pack_open(&k, r->path)) != 0) {
        r->damaged = is_damage(r, why);
        return;
    }
    packed = piece(&k, &k.p.index, r);
    if (packed != NULL && r->w == NULL) {
        r->x = aptpack_index(&k.p, slice_make(packed, k.p.index.packed), &r->damaged);
        r->rc = r->x != NULL ? 1 : -2;
    } else if (packed != NULL) {
        found = aptpack_find(&k.p, slice_make(packed, k.p.index.packed), r->id, &w, &r->damaged);
        if (found == 0)
            r->rc = -1;
        b = found == 1 ? piece(&k, &w, r) : NULL;
        if (b != NULL)
            r->text = aptpack_unpack(&w, slice_make(b, w.packed), k.about.head, &r->len, &r->damaged);
        if (r->text != NULL)
            r->rc = 1;
        free(b);
    }
    free(packed);
    pack_close(&k);
}

/* The file in use could not be read: is it another one now, or the right one after all? */
static void unreadable(airports *a)
{
    if (a->own_file) {
        a->bad_id = a->id;
        a->good = 0;
        a->why = AIRPORTS_WHY_BAD_FILE;
        a->version++;
        log_warn(TE(server_airports_log_no_file), a->file);
        return;
    }
    if (a->checked) {
        a->broken = 1;
        a->why = AIRPORTS_WHY_READ;
        return;
    }
    log_warn(TE(server_airports_log_damaged));
    a->have = NULL; /* the next tick looks, and fetches it again if it has to */
    a->version++;
    a->retry_ms = 0;
}

static void read_done(job *j)
{
    reading *r = (reading *)j;
    airports *a = r->a;
    long long now = a->now_ms();
    a->reading--;
    if (r->w != NULL) {
        r->w->ready = 1;
        r->w->rc = r->rc;
        r->w->text = r->text;
        r->w->len = r->len;
        r->w->drop_ms = now + AIRPORTS_UNCLAIMED_MS;
    } else {
        list *n = r->x != NULL ? calloc(1, sizeof *n) : NULL;
        a->listing = 0;
        if (n != NULL) {
            n->x = r->x;
            n->version = r->version;
            n->free_ms = now + AIRPORTS_KEEP_MS;
            n->next = a->lists;
            a->lists = n;
        } else {
            aptdat_index_free(r->x);
            a->list_again_ms = now + 10000;
        }
    }
    if (r->damaged && r->version == a->version && !a->stopping)
        unreadable(a);
    free(r);
}

static int read_start(airports *a, wanted *w)
{
    reading *r = calloc(1, sizeof *r);
    if (r == NULL)
        return -1;
    r->base.run = read_run;
    r->base.done = read_done;
    r->a = a;
    r->version = a->version;
    r->w = w;
    if (w != NULL)
        memcpy(r->id, w->id, sizeof r->id);
    r->own_file = a->own_file;
    if (a->own_file)
        snprintf(r->path, sizeof r->path, "%s", a->file);
    else
        path_of(a, a->have->name, "", r->path);
    a->reading++;
    workers_submit(a->w, &r->base);
    return 0;
}

int airports_index(void *ctx, const aptdat_index **out)
{
    airports *a = ctx;
    list *n;
    *out = NULL;
    look_again(a);
    if (state(a) != AIRPORTS_READY)
        return -1;
    for (n = a->lists; n != NULL; n = n->next)
        if (n->version == a->version) {
            n->holds++;
            *out = n->x;
            return 1;
        }
    if (a->listing)
        return 0;
    if (a->list_again_ms != 0 && a->now_ms() < a->list_again_ms)
        return -1;
    a->list_again_ms = 0;
    if (read_start(a, NULL) != 0)
        return -1;
    a->listing = 1;
    return 0;
}

void airports_index_done(void *ctx, const aptdat_index *x)
{
    airports *a = ctx;
    list *n;
    for (n = a->lists; n != NULL; n = n->next)
        if (n->x == x && n->holds > 0 && --n->holds == 0)
            n->free_ms = a->now_ms() + AIRPORTS_KEEP_MS;
}

static void want_free(wanted *w)
{
    free(w->text);
    memset(w, 0, sizeof *w);
}

int airports_text(void *ctx, const char *id, char **text, size_t *len)
{
    airports *a = ctx;
    wanted *room = NULL;
    size_t i;
    int rc;
    *text = NULL;
    *len = 0;
    look_again(a);
    if (id[0] == '\0' || strlen(id) > ID_MAX)
        return -1;
    for (i = 0; i < AIRPORTS_TEXTS; i++) {
        wanted *w = &a->want[i];
        if (w->id[0] == '\0')
            room = w;
        else if (strcmp(w->id, id) == 0) {
            if (!w->ready)
                return 0;
            rc = w->rc;
            if (rc == 1) {
                *text = w->text;
                *len = w->len;
                w->text = NULL;
            }
            want_free(w);
            return rc;
        }
    }
    if (state(a) != AIRPORTS_READY)
        return -2;
    if (room == NULL)
        return 0; /* the others first */
    memcpy(room->id, id, strlen(id) + 1u);
    if (read_start(a, room) != 0) {
        want_free(room);
        return -2;
    }
    return 0;
}

/* ---- the loop ----------------------------------------------------------------------- */

static int soon(long long at, long long now, int max_ms)
{
    long long d = at > now ? at - now : 0;
    return max_ms < 0 || d < max_ms ? (int)d : max_ms;
}

int airports_threads_wait_ms(airports *a, long long now, int max_ms)
{
    const list *n;
    size_t i;
    if (a == NULL)
        return max_ms;
    if (a->dl != NULL && !a->fetching)
        max_ms = 0;
    if (!a->stopping && a->sweep && !a->fetching && !a->deleting && a->reading == 0)
        max_ms = 0;
    if (to_fetch(a) && !a->fetching && !a->deleting && !a->sweep)
        max_ms = soon(a->retry_ms, now, max_ms);
    for (n = a->lists; n != NULL; n = n->next)
        if (n->holds == 0)
            max_ms = soon(n->version != a->version ? now : n->free_ms, now, max_ms);
    for (i = 0; i < AIRPORTS_TEXTS; i++)
        if (a->want[i].ready)
            max_ms = soon(a->want[i].drop_ms, now, max_ms);
    return max_ms;
}

/* all: also what is kept for whoever comes next. */
static void give_back(airports *a, long long now, int all)
{
    list **p = &a->lists;
    size_t i;
    while (*p != NULL) {
        list *n = *p;
        if (n->holds > 0 || (!all && n->version == a->version && now < n->free_ms)) {
            p = &n->next;
            continue;
        }
        *p = n->next;
        aptdat_index_free(n->x);
        free(n);
    }
    for (i = 0; i < AIRPORTS_TEXTS; i++)
        if (a->want[i].ready && (all || now >= a->want[i].drop_ms))
            want_free(&a->want[i]);
}

void airports_threads_tick(airports *a, long long now)
{
    if (a == NULL)
        return;
    if (a->dl != NULL && !a->fetching) {
        workers *k = a->dl; /* it has nothing to do any more, so this does not wait */
        a->dl = NULL;
        workers_stop(k);
    }
    if (a->lists != NULL || a->want[0].ready || a->want[1].ready || a->want[2].ready || a->want[3].ready)
        give_back(a, now, 0);
    if (a->stopping || a->fetching || a->deleting)
        return;
    if (a->sweep) {
        if (a->reading == 0) /* Windows deletes no file that somebody reads */
            sweep_start(a);
    } else if (to_fetch(a) && now >= a->retry_ms)
        fetch_start(a);
}

void airports_threads_rest(airports *a)
{
    if (a != NULL)
        give_back(a, a->now_ms(), 1);
}

/* ---- what there is ---------------------------------------------------------------------- */

void airports_get(airports *a, airports_info *out)
{
    const airports_pin *pin = a->npins > 0 ? &a->pins[0] : NULL;
    memset(out, 0, sizeof *out);
    out->state = airports_state(a, &out->percent);
    out->mode = a->mode;
    out->own_file = a->own_file;
    out->by_setting = a->mode == AIRPORTS_ACCEPTED;
    out->record = a->rec;
    if (a->own_file ? a->good : a->have != NULL) {
        snprintf(out->title, sizeof out->title, "%s", a->title);
        snprintf(out->date, sizeof out->date, "%s", a->date);
        out->size = a->own_file ? a->id.size : a->have->size;
        out->airports = a->count;
    } else if (!a->own_file && pin != NULL) {
        snprintf(out->title, sizeof out->title, "%s", pin->title);
        snprintf(out->date, sizeof out->date, "%s", pin->date);
        out->size = pin->size;
    }
    out->newer = a->have != NULL && to_fetch(a);
    out->why = a->why;
    out->why_mb = a->why_mb;
    if (!a->own_file && pin != NULL) {
        const char *host;
        size_t n = host_of(a->url[0] != '\0' ? a->url : pin->url, &host);
        snprintf(out->host, sizeof out->host, "%.*s", (int)(n < sizeof out->host ? n : sizeof out->host - 1u), host);
    }
}

void airports_why(const airports_info *i, text_lang lang, char *out, size_t cap)
{
    text_ref t = NULL;
    switch (i->why) {
    case AIRPORTS_WHY_NO_CURL: t = TR(server_airports_why_no_curl); break;
    case AIRPORTS_WHY_CONNECTION: t = TR(server_airports_why_connection); break;
    case AIRPORTS_WHY_NOT_THERE: t = TR(server_airports_why_not_there); break;
    case AIRPORTS_WHY_CHECKSUM: t = TR(server_airports_why_checksum); break;
    case AIRPORTS_WHY_SPACE: text_snprintf(out, cap, TL(lang, server_airports_why_space), i->why_mb); return;
    case AIRPORTS_WHY_WRITE: t = TR(server_airports_why_write); break;
    case AIRPORTS_WHY_MEMORY: t = TR(server_airports_why_memory); break;
    case AIRPORTS_WHY_READ: t = TR(server_airports_why_read); break;
    case AIRPORTS_WHY_NO_FILE: t = TR(server_airports_why_no_file); break;
    case AIRPORTS_WHY_BAD_FILE: t = TR(server_airports_why_bad_file); break;
    default: break;
    }
    snprintf(out, cap, "%s", t != NULL ? text_get(lang, t) : "");
}

void airports_metrics_cb(void *ctx, buf *out)
{
    const airports *a = ctx;
    if (!allowed(a))
        return;
    prom_gauge1(out, "openfsd_airports_ready", TE(server_airports_log_metric_ready), state(a) == AIRPORTS_READY);
    if (a->own_file)
        return;
    prom_head(out, "openfsd_airports_fetches_total", "counter", TE(server_airports_log_metric_fetches));
    prom_u64(out, "openfsd_airports_fetches_total", "result=\"fetched\"", a->fetched);
    prom_u64(out, "openfsd_airports_fetches_total", "result=\"failed\"", a->failed);
    prom_counter1(out, "openfsd_airports_bytes_total", TE(server_airports_log_metric_bytes), a->bytes);
}

/* ---- the beginning and the end ------------------------------------------------------------- */

typedef struct {
    const airports *a;
    int others;
} counting;

static void count_others(void *ctx, const char *name)
{
    counting *c = ctx;
    if (ours(name) && (c->a->have == NULL || strcmp(name, c->a->have->name) != 0))
        c->others++;
}

/* What is on the disk already: the newest of the files that this program knows. Whether it is the right one was looked at when it
 * came; here its length and its beginning are, and each piece of it when it is read. */
static void find(airports *a)
{
    char path[PATH_LEN];
    size_t i;
    counting c;
    if (a->own_file) {
        looking k;
        memset(&k, 0, sizeof k);
        k.a = a;
        if (!allowed(a))
            return;
        look_run(&k.base);
        look_apply(&k);
        return;
    }
    for (i = 0; i < a->npins && a->have == NULL; i++) {
        packfile k;
        fs_id id;
        path_of(a, a->pins[i].name, "", path);
        if (fs_identify(path, &id) != 0 || id.size != a->pins[i].size || pack_open(&k, path) != 0)
            continue;
        a->have = &a->pins[i];
        snprintf(a->title, sizeof a->title, "%s", a->have->title);
        snprintf(a->date, sizeof a->date, "%s", a->have->date);
        in_use(a, &k.p);
        pack_close(&k);
    }
    c.a = a;
    c.others = 0;
    if (a->have == &a->pins[0] || (a->mode == AIRPORTS_ASK && a->rec.at != 0 && !a->rec.accepted))
        (void)fs_list_dir(a->dir, count_others, &c);
    if (a->mode == AIRPORTS_ASK && a->rec.at != 0 && !a->rec.accepted) { /* taken back while this server was off */
        c.others += a->have != NULL;
        a->have = NULL;
    }
    a->sweep = c.others > 0;
}

airports *airports_new(loop *l, workers *w, store *db, const airports_config *c)
{
    airports *a = calloc(1, sizeof *a);
    if (a == NULL)
        return NULL;
    mutex_init(&a->mu);
    a->l = l;
    a->w = w;
    a->db = db;
    a->mode = c->mode;
    a->now_ms = c->now_ms != NULL ? c->now_ms : loop_now_ms;
    a->pins = c->pins != NULL ? c->pins : PINS;
    a->npins = c->pins != NULL ? c->npins : sizeof PINS / sizeof PINS[0];
    a->own_file = c->file != NULL && c->file[0] != '\0';
    if ((c->url != NULL && c->url[0] != '\0' && airports_url_problem(c->url) != NULL) ||
        (c->dir != NULL && strlen(c->dir) >= sizeof a->dir) || (a->own_file && strlen(c->file) >= sizeof a->file)) {
        airports_free(a);
        return NULL;
    }
    snprintf(a->url, sizeof a->url, "%s", c->url != NULL ? c->url : "");
    snprintf(a->dir, sizeof a->dir, "%s", c->dir != NULL ? c->dir : ".");
    snprintf(a->file, sizeof a->file, "%s", a->own_file ? c->file : "");
    if (a->mode == AIRPORTS_NEVER)
        return a;
    child_setup();
    if (c->curl != NULL)
        snprintf(a->curl, sizeof a->curl, "%s", c->curl);
    else if (child_find("curl", a->curl, sizeof a->curl) != 0)
        a->curl[0] = '\0';
    a->record_ms = a->now_ms();
    if (a->mode == AIRPORTS_ACCEPTED) {
        (void)record_read(db, AIRPORTS_KEY_SETTING, &a->rec);
        log_info(TE(server_airports_log_by_setting));
    } else
        (void)record_read(db, AIRPORTS_KEY, &a->rec);
    find(a);
    if (a->mode == AIRPORTS_ACCEPTED && !a->rec.accepted) {
        memset(&a->rec, 0, sizeof a->rec);
        airports_reload(a); /* writes it down */
    }
    return a;
}

void airports_stop(airports *a)
{
    workers *k;
    if (a == NULL || a->stopping)
        return;
    mutex_lock(&a->mu);
    a->stopping = 1;
    mutex_unlock(&a->mu);
    k = a->dl;
    a->dl = NULL;
    if (k != NULL)
        workers_stop(k); /* runs fetch_done */
}

void airports_free(airports *a)
{
    size_t i;
    if (a == NULL)
        return;
    airports_stop(a);
    while (a->lists != NULL) {
        list *n = a->lists;
        a->lists = n->next;
        aptdat_index_free(n->x);
        free(n);
    }
    for (i = 0; i < AIRPORTS_TEXTS; i++)
        free(a->want[i].text);
    mutex_destroy(&a->mu);
    free(a);
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: facility data from the operator (docs/v2-server.md#facility-data).
 *
 * With --v2-facility-dir, the server reads the facility data its operator
 * placed there, the same layout a NAS-family client keeps:
 *
 *   ARTCCs/<id>.json        facility documents (positions, STARS and ERAM
 *                           adaptation, ATPA volumes, scratchpad rules ...)
 *   NavData.dat             airports, runways, fixes, airways, procedures
 *   AircraftCwt.json, AircraftSpecs.json   wake classes (else built in)
 *   Aliases/<id>.txt, VideoMaps/<id>/<map>.geojson,
 *   TowerCabImages/<id>/<image>.jpg, SafetyLogic/<id>/<facility>.geojson
 *
 * A worker scans the directory every minute: it hashes new or changed
 * files (SHA-256; a file keeps its hash while its size and time stay),
 * writes the manifest (every file's hash, size and path) and, when a
 * facility document, the navigation data or an aircraft file changed,
 * parses them again. The loop thread takes the result: the file index
 * clients fetch from (FILE_REQUEST), and the model the facility automation
 * runs on (atcauto.c). A document that does not parse is logged and left
 * out (the one parsed before stays); navigation data that does not parse
 * keeps the model as it was.
 *
 * Files are served in pieces read on workers: a connection queues up to
 * four requests; each pass, a connection whose stream has room and whose
 * byte allowance allows gets its next piece read. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/log.h"
#include "crypto/crypto.h"
#include "net/fs.h"
#include "v2srv/fac.h"
#include "v2srv/internal.h"

#define SCAN_MS 60000
#define PIECE 32768u             /* bytes read at a time for one connection */
#define ROOM 65536u              /* a connection's stream keeps at most this much more pending */
#define RATE_BPS (2.0 * 1048576.0)
#define RATE_BURST (2.0 * 1048576.0)
#define QUEUE 4u
#define MANIFEST_HEAD "openfsd-facility-files 1\n"

/* ---- the scan (worker) ------------------------------------------------------------------- */

struct v2s_fd_job {
    job base;
    v2srv *v;                    /* NULL once the server stopped */
    char dir[512];
    v2s_ffile *old;              /* the index before (hashes kept) */
    size_t nold;
    int have_model;              /* the loop thread has a model */
    v2s_ffile *f;
    size_t nf, capf;
    uint8_t *manifest;
    size_t mlen;
    uint8_t root[32];
    int changed;                 /* the index differs */
    int core_changed;            /* a document, the navigation data or an aircraft file differs */
    v2s_fmodel *model;           /* parsed (core_changed or no model yet), else NULL */
    char err[2048];              /* problems, one per line */
    int fatal;                   /* the directory could not be read */
};

static void jerr(struct v2s_fd_job *j, const char *a, const char *b)
{
    size_t n = strlen(j->err);
    if (n + 4u >= sizeof j->err)
        return;
    snprintf(j->err + n, sizeof j->err - n, "%s%s%s\n", a, b ? ": " : "", b ? b : "");
}

/* A name we serve: letters, digits, '.', '-', '_' and ' ', not hidden. */
static int name_ok(const char *s)
{
    size_t n = strlen(s), i;
    if (n == 0 || n > 96 || s[0] == '.')
        return 0;
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' ||
              c == '_' || c == ' '))
            return 0;
    }
    return 1;
}

typedef struct {
    char (*names)[100];
    size_t n, cap;
} names;

static void add_name(void *ctx, const char *name)
{
    names *s = ctx;
    if (!name_ok(name) || s->n >= V2S_FF_FILES)
        return;
    if (s->n == s->cap) {
        size_t nc = s->cap ? s->cap * 2u : 64u;
        char (*p)[100] = realloc(s->names, nc * sizeof *p);
        if (p == NULL)
            return;
        s->names = p;
        s->cap = nc;
    }
    memcpy(s->names[s->n++], name, strlen(name) + 1u);
}

static int by_name(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

static void list(const char *dir, names *out)
{
    memset(out, 0, sizeof *out);
    (void)fs_list_dir(dir, add_name, out);
    if (out->n > 1)
        qsort(out->names, out->n, sizeof out->names[0], by_name);
}

/* The size of a regular file (-1: not one we can read). */
static long long file_size(const char *path)
{
    FILE *f = fopen(path, "rb");
    long n;
    if (f == NULL)
        return -1;
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0) {
        fclose(f);
        return -1;
    }
    fclose(f);
    return (long long)n;
}

static int hash_file(const char *path, uint8_t out[32])
{
    FILE *f = fopen(path, "rb");
    unsigned char tmp[65536];
    size_t k;
    sha256_ctx c;
    int bad;
    if (f == NULL)
        return -1;
    sha256_init(&c);
    while ((k = fread(tmp, 1, sizeof tmp, f)) > 0)
        sha256_update(&c, tmp, k);
    bad = ferror(f);
    fclose(f);
    if (bad)
        return -1;
    sha256_final(&c, out);
    return 0;
}

static const v2s_ffile *old_of(const struct v2s_fd_job *j, const char *rel)
{
    size_t lo = 0, hi = j->nold;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2u;
        int c = strcmp(j->old[mid].path, rel);
        if (c == 0)
            return &j->old[mid];
        if (c < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return NULL;
}

/* One file: rel is its path in the directory. */
static void take(struct v2s_fd_job *j, const char *rel)
{
    char path[700];
    long long size, mt = 0;
    const v2s_ffile *o;
    v2s_ffile *x;
    if (strlen(rel) >= V2S_FF_PATH || j->nf >= V2S_FF_FILES)
        return;
    snprintf(path, sizeof path, "%s/%s", j->dir, rel);
    if ((size = file_size(path)) < 0 || fs_mtime(path, &mt) != 0)
        return; /* a directory, or gone */
    if (size > (long long)V2S_FF_SIZE) {
        jerr(j, rel, "larger than 64 MiB: not served");
        return;
    }
    if (j->nf == j->capf) {
        size_t nc = j->capf ? j->capf * 2u : 256u;
        v2s_ffile *p = realloc(j->f, nc * sizeof *p);
        if (p == NULL)
            return;
        j->f = p;
        j->capf = nc;
    }
    x = &j->f[j->nf];
    memset(x, 0, sizeof *x);
    memcpy(x->path, rel, strlen(rel) + 1u);
    x->size = size;
    x->mtime = mt;
    o = old_of(j, rel);
    /* Times are in seconds: a file changed within the last two may change again unseen. */
    if (o != NULL && o->size == size && o->mtime == mt && mt < (long long)time(NULL) - 2) {
        memcpy(x->hash, o->hash, 32);
    } else {
        if (hash_file(path, x->hash) != 0)
            return;
        j->changed = 1;
        if (strncmp(rel, "ARTCCs/", 7) == 0 || strcmp(rel, "NavData.dat") == 0 || strncmp(rel, "Aircraft", 8) == 0 ||
            strncmp(rel, "SafetyLogic/", 12) == 0)
            j->core_changed = 1;
    }
    j->nf++;
}

/* Files of dir/sub (sub "" the top), and one level of subdirectories for
 * the folders kept per ARTCC. */
static void walk(struct v2s_fd_job *j)
{
    static const char *const flat[] = {"ARTCCs", "Aliases"};
    static const char *const per_artcc[] = {"VideoMaps", "TowerCabImages", "SafetyLogic"};
    static const char *const top[] = {"NavData.dat", "AircraftCwt.json", "AircraftSpecs.json"};
    char path[700], rel[V2S_FF_PATH + 120];
    names a, b;
    size_t i, k, q;
    for (i = 0; i < sizeof top / sizeof top[0]; i++)
        take(j, top[i]);
    for (i = 0; i < sizeof flat / sizeof flat[0]; i++) {
        snprintf(path, sizeof path, "%s/%s", j->dir, flat[i]);
        list(path, &a);
        for (k = 0; k < a.n; k++) {
            snprintf(rel, sizeof rel, "%s/%s", flat[i], a.names[k]);
            take(j, rel);
        }
        free(a.names);
    }
    for (i = 0; i < sizeof per_artcc / sizeof per_artcc[0]; i++) {
        snprintf(path, sizeof path, "%s/%s", j->dir, per_artcc[i]);
        list(path, &a);
        for (k = 0; k < a.n; k++) {
            snprintf(path, sizeof path, "%s/%s/%s", j->dir, per_artcc[i], a.names[k]);
            list(path, &b);
            for (q = 0; q < b.n; q++) {
                snprintf(rel, sizeof rel, "%s/%s/%s", per_artcc[i], a.names[k], b.names[q]);
                take(j, rel);
            }
            free(b.names);
        }
        free(a.names);
    }
}

static int by_path(const void *a, const void *b) { return strcmp(((const v2s_ffile *)a)->path, ((const v2s_ffile *)b)->path); }

static void make_manifest(struct v2s_fd_job *j)
{
    buf b;
    size_t i;
    buf_init(&b, 1u << 24);
    buf_puts(&b, MANIFEST_HEAD);
    for (i = 0; i < j->nf; i++) {
        static const char hex[] = "0123456789abcdef";
        char h[65], num[24];
        size_t k;
        for (k = 0; k < 32; k++) {
            h[2 * k] = hex[j->f[i].hash[k] >> 4];
            h[2 * k + 1] = hex[j->f[i].hash[k] & 15u];
        }
        h[64] = '\0';
        (void)nas_dec(num, sizeof num, j->f[i].size, 0);
        buf_puts(&b, h);
        buf_putc(&b, ' ');
        buf_puts(&b, num);
        buf_putc(&b, ' ');
        buf_puts(&b, j->f[i].path);
        buf_putc(&b, '\n');
    }
    if (b.err) {
        buf_free(&b);
        jerr(j, "the manifest", "too large");
        return;
    }
    j->manifest = malloc(b.len ? b.len : 1u);
    if (j->manifest != NULL) {
        memcpy(j->manifest, b.p, b.len);
        j->mlen = b.len;
        sha256(j->manifest, j->mlen, j->root);
    }
    buf_free(&b);
}

static uint8_t *slurp(const char *path, size_t max, size_t *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *p;
    size_t n = 0, cap = 1u << 16;
    if (f == NULL)
        return NULL;
    p = malloc(cap + 1u);
    while (p != NULL) {
        size_t k;
        if (n == cap) {
            uint8_t *q;
            if (cap >= max) {
                free(p);
                p = NULL;
                break;
            }
            cap *= 2u;
            q = realloc(p, cap + 1u);
            if (q == NULL) {
                free(p);
                p = NULL;
                break;
            }
            p = q;
        }
        k = fread(p + n, 1, cap - n, f);
        if (k == 0)
            break;
        n += k;
    }
    if (p != NULL && ferror(f)) {
        free(p);
        p = NULL;
    }
    fclose(f);
    if (p != NULL)
        p[n] = 0;
    *len = n;
    return p;
}

/* The surface geometry of every ASDE-X facility: the operator's
 * SafetyLogic/<ARTCC>/<facility>.geojson, else the airport's runways from
 * NavData. */
static void surfaces(struct v2s_fd_job *j, v2s_fmodel *m)
{
    size_t i, f;
    for (i = 0; i < m->nartcc; i++) {
        const nas_artcc *a = &m->artcc[i];
        for (f = 0; f < a->nfac; f++) {
            const nas_fac *x = &a->fac[f];
            const nas_airport *apt;
            v2s_fsurf *g;
            char rel[200], path[sizeof j->dir + sizeof rel], why[128];
            uint8_t *d;
            size_t len;
            if (!x->has_asdex || !x->has_tower)
                continue;
            g = realloc(m->surf, (m->nsurf + 1u) * sizeof *g);
            if (g == NULL)
                return;
            m->surf = g;
            g = &m->surf[m->nsurf];
            memset(g, 0, sizeof *g);
            if ((g->ap = calloc(1, sizeof *g->ap)) == NULL)
                return;
            memcpy(g->artcc, a->id, sizeof g->artcc);
            memcpy(g->fac, x->id, sizeof g->fac);
            apt = nas_navdata_airport(&m->nav, x->id);
            nas_cat(rel, sizeof rel, "SafetyLogic/", a->id, "/", x->id, ".geojson", (const char *)NULL);
            nas_cat(path, sizeof path, j->dir, "/", rel, (const char *)NULL);
            if ((d = slurp(path, V2S_FF_SIZE, &len)) != NULL) {
                why[0] = '\0';
                if (nas_sl_from_geojson(g->ap, (const char *)d, len, apt ? apt->elevation_ft : 0.0, why, sizeof why) ==
                    0) {
                    free(d);
                    m->nsurf++;
                    continue;
                }
                jerr(j, rel, why[0] ? why : "not a safety logic document");
                nas_sl_free(g->ap);
                memset(g->ap, 0, sizeof *g->ap);
                free(d);
            }
            if (apt != NULL && nas_sl_from_navdata(g->ap, &m->nav, apt) == 0) {
                m->nsurf++;
                continue;
            }
            nas_sl_free(g->ap);
            free(g->ap);
        }
    }
}

static void parse(struct v2s_fd_job *j)
{
    v2s_fmodel *m = calloc(1, sizeof *m);
    char path[700], why[200];
    size_t i, len;
    uint8_t *d;
    int any_ac = 0;
    if (m == NULL)
        return;
    snprintf(path, sizeof path, "%s/NavData.dat", j->dir);
    if ((d = slurp(path, V2S_FF_SIZE, &len)) == NULL) {
        jerr(j, "NavData.dat", "missing or unreadable");
        free(m);
        return;
    }
    why[0] = '\0';
    if (nas_navdata_parse(&m->nav, d, len, why, sizeof why) != 0) {
        jerr(j, "NavData.dat", why);
        free(d);
        free(m);
        return;
    }
    free(d);
    for (i = 0; i < j->nf; i++) {
        const char *rel = j->f[i].path;
        size_t n = strlen(rel);
        nas_artcc *p;
        if (strncmp(rel, "ARTCCs/", 7) != 0 || n < 13 || strcmp(rel + n - 5, ".json") != 0)
            continue;
        snprintf(path, sizeof path, "%s/%s", j->dir, rel);
        if ((d = slurp(path, V2S_FF_SIZE, &len)) == NULL) {
            jerr(j, rel, "unreadable");
            continue;
        }
        p = realloc(m->artcc, (m->nartcc + 1u) * sizeof *p);
        if (p == NULL) {
            free(d);
            break;
        }
        m->artcc = p;
        memset(&m->artcc[m->nartcc], 0, sizeof m->artcc[0]);
        why[0] = '\0';
        if (nas_artcc_parse(&m->artcc[m->nartcc], (const char *)d, len, why, sizeof why) != 0)
            jerr(j, rel, why[0] ? why : "not a facility document");
        else
            m->nartcc++;
        free(d);
    }
    for (i = 0; i < 2; i++) {
        static const char *const files[2] = {"AircraftCwt.json", "AircraftSpecs.json"};
        snprintf(path, sizeof path, "%s/%s", j->dir, files[i]);
        if ((d = slurp(path, V2S_FF_SIZE, &len)) == NULL)
            continue;
        if ((i == 0 ? nas_acdata_load_cwt(&m->ac, (const char *)d, len)
                    : nas_acdata_load_specs(&m->ac, (const char *)d, len)) != 0)
            jerr(j, files[i], "not a list of aircraft types");
        else
            any_ac = 1;
        free(d);
    }
    if (!any_ac)
        (void)nas_acdata_builtin(&m->ac);
    surfaces(j, m);
    if (m->nartcc == 0) {
        jerr(j, "ARTCCs", "no facility document parses");
        v2s_fmodel_free(m);
        return;
    }
    j->model = m;
}

static void ignore_name(void *ctx, const char *name)
{
    (void)ctx;
    (void)name;
}

static void fd_run(job *base)
{
    struct v2s_fd_job *j = (struct v2s_fd_job *)base;
    if (fs_list_dir(j->dir, ignore_name, NULL) != 0) {
        jerr(j, j->dir, "cannot be read");
        j->fatal = 1;
        return;
    }
    walk(j);
    if (j->nf > 1)
        qsort(j->f, j->nf, sizeof j->f[0], by_path);
    if (j->nf != j->nold)
        j->changed = 1;
    if (j->changed) {
        size_t i;
        /* a file gone also changes the core */
        for (i = 0; i < j->nold && !j->core_changed; i++) {
            const char *rel = j->old[i].path;
            if (strncmp(rel, "ARTCCs/", 7) == 0 || strcmp(rel, "NavData.dat") == 0 || strncmp(rel, "Aircraft", 8) == 0 ||
            strncmp(rel, "SafetyLogic/", 12) == 0) {
                size_t lo = 0, hi = j->nf;
                int found = 0;
                while (lo < hi && !found) {
                    size_t mid = (lo + hi) / 2u;
                    int c = strcmp(j->f[mid].path, rel);
                    if (c == 0)
                        found = 1;
                    else if (c < 0)
                        lo = mid + 1u;
                    else
                        hi = mid;
                }
                if (!found)
                    j->core_changed = 1;
            }
        }
        make_manifest(j);
    }
    if (j->core_changed || !j->have_model)
        parse(j);
}

void v2s_fmodel_free(v2s_fmodel *m)
{
    size_t i;
    if (m == NULL)
        return;
    for (i = 0; i < m->nartcc; i++)
        nas_artcc_free(&m->artcc[i]);
    free(m->artcc);
    for (i = 0; i < m->nsurf; i++) {
        nas_sl_free(m->surf[i].ap);
        free(m->surf[i].ap);
    }
    free(m->surf);
    nas_navdata_free(&m->nav);
    nas_acdata_free(&m->ac);
    free(m);
}

const nas_sl_airport *v2s_fac_surface(const v2s_fmodel *m, const char *fac)
{
    size_t i;
    for (i = 0; m != NULL && fac != NULL && i < m->nsurf; i++)
        if (strcmp(m->surf[i].fac, fac) == 0)
            return m->surf[i].ap;
    return NULL;
}

const nas_artcc *v2s_fac_artcc(const v2s_fmodel *m, const char *id)
{
    size_t i;
    for (i = 0; m != NULL && id != NULL && i < m->nartcc; i++)
        if (strcmp(m->artcc[i].id, id) == 0)
            return &m->artcc[i];
    return NULL;
}

static void fd_done(job *base)
{
    struct v2s_fd_job *j = (struct v2s_fd_job *)base;
    v2srv *v = j->v;
    v2s_fac *fc = v != NULL ? v->fac : NULL;
    if (fc != NULL) {
        fc->job = NULL;
        fc->scans++;
        if (j->err[0] && strcmp(fc->err, j->err) != 0) {
            const char *p = j->err;
            while (*p) {
                const char *nl = strchr(p, '\n');
                size_t n = nl ? (size_t)(nl - p) : strlen(p);
                log_warn("v2 facility data: %.*s", (int)n, p);
                p += n + (nl ? 1u : 0u);
            }
        }
        snprintf(fc->err, sizeof fc->err, "%s", j->err);
        if (!j->fatal && j->changed && j->manifest != NULL) {
            free(fc->f);
            fc->f = j->f;
            fc->nf = j->nf;
            j->f = NULL;
            free(fc->manifest);
            fc->manifest = j->manifest;
            fc->mlen = j->mlen;
            memcpy(fc->root, j->root, 32);
            j->manifest = NULL;
            log_info("v2 facility data: %lu files", (unsigned long)fc->nf);
        }
        if (j->model != NULL) {
            size_t i;
            v2s_fmodel_free(fc->m);
            fc->m = j->model;
            j->model = NULL;
            fc->gen++;
            for (i = 0; i < fc->m->nartcc; i++)
                log_info("v2 facility data: %s (%lu facilities, %lu positions)", fc->m->artcc[i].id,
                         (unsigned long)fc->m->artcc[i].nfac, (unsigned long)fc->m->artcc[i].npos);
            v2s_auto_model(v);
        }
    }
    v2s_fmodel_free(j->model);
    free(j->manifest);
    free(j->f);
    free(j->old);
    free(j);
}

static void scan(v2srv *v)
{
    v2s_fac *fc = v->fac;
    struct v2s_fd_job *j;
    if (fc->job != NULL || strlen(v->cfg.facility_dir) >= sizeof j->dir)
        return;
    if ((j = calloc(1, sizeof *j)) == NULL)
        return;
    j->base.run = fd_run;
    j->base.done = fd_done;
    j->v = v;
    memcpy(j->dir, v->cfg.facility_dir, strlen(v->cfg.facility_dir) + 1u);
    if (fc->nf > 0 && (j->old = malloc(fc->nf * sizeof *j->old)) != NULL) {
        memcpy(j->old, fc->f, fc->nf * sizeof *j->old);
        j->nold = fc->nf;
    }
    j->have_model = fc->m != NULL;
    fc->job = j;
    if (v->w) {
        workers_submit(v->w, &j->base);
    } else {
        fd_run(&j->base);
        fd_done(&j->base);
    }
}

void v2s_fac_start(v2srv *v)
{
    if (v->cfg.facility_dir == NULL || !v->cfg.facility_dir[0])
        return;
    if ((v->fac = calloc(1, sizeof *v->fac)) == NULL)
        return;
    v2s_auto_start(v);
    scan(v);
    v->fac->next_ms = v2s_wall_ms(v) + (v->cfg.facility_poll_ms ? (long long)v->cfg.facility_poll_ms : SCAN_MS);
}

void v2s_fac_tick(v2srv *v)
{
    long long now = v2s_wall_ms(v);
    if (v->fac == NULL || now < v->fac->next_ms)
        return;
    v->fac->next_ms = now + (v->cfg.facility_poll_ms ? (long long)v->cfg.facility_poll_ms : SCAN_MS);
    scan(v);
}

/* ---- serving files ------------------------------------------------------------------------ */

typedef struct {
    uint32_t req_id;
    uint8_t hash[32];
    uint64_t offset, end;        /* still to send: [offset, end) */
    int manifest;
} fq;

struct v2s_fread;

struct v2s_ffetch {
    v2s_sess *s;
    fq q[QUEUE];
    unsigned nq;
    struct v2s_fread *busy;      /* a piece being read */
    double tokens;
    long long t;
};

struct v2s_fread {
    job base;
    v2srv *v;                    /* NULL once the server stopped */
    v2s_sess *s;                 /* NULL once the session went */
    char path[700];
    long long size, mtime;       /* as indexed */
    uint64_t offset;
    uint32_t len;
    uint8_t *data;
    int bad;                     /* the file changed or cannot be read */
};

static struct v2s_ffetch *fetch_of(v2s_fac *fc, v2s_sess *s, int make)
{
    size_t i;
    for (i = 0; i < fc->nfetch; i++)
        if (fc->fetch[i].s == s)
            return &fc->fetch[i];
    if (!make)
        return NULL;
    if (fc->nfetch == fc->capfetch) {
        size_t nc = fc->capfetch ? fc->capfetch * 2u : 8u;
        struct v2s_ffetch *p = realloc(fc->fetch, nc * sizeof *p);
        if (p == NULL)
            return NULL;
        fc->fetch = p;
        fc->capfetch = nc;
    }
    memset(&fc->fetch[fc->nfetch], 0, sizeof fc->fetch[0]);
    fc->fetch[fc->nfetch].s = s;
    fc->fetch[fc->nfetch].tokens = RATE_BURST;
    fc->fetch[fc->nfetch].t = v2s_wall_ms(s->srv);
    return &fc->fetch[fc->nfetch++];
}

static void fetch_drop(v2s_fac *fc, struct v2s_ffetch *f)
{
    if (f->busy != NULL)
        f->busy->s = NULL;
    *f = fc->fetch[--fc->nfetch];
}

static const v2s_ffile *file_by_hash(const v2s_fac *fc, const uint8_t *h)
{
    size_t i;
    for (i = 0; i < fc->nf; i++)
        if (memcmp(fc->f[i].hash, h, 32) == 0)
            return &fc->f[i];
    return NULL;
}

static void send_data(v2s_sess *s, const fq *r, uint64_t size, uint64_t off, const uint8_t *p, size_t n, uint8_t flags)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_FILE_DATA);
    m.u.file_data.req_id = r->req_id;
    m.u.file_data.hash = slice_make((const char *)r->hash, 32);
    m.u.file_data.size = flags ? 0 : size;
    m.u.file_data.offset = flags ? 0 : off;
    m.u.file_data.flags = flags;
    m.u.file_data.data = slice_make((const char *)p, n);
    (void)v2s_send(s, &m);
}

/* Bytes of the head request, in chunks; the request ends when sent. */
static void send_range(v2s_sess *s, struct v2s_ffetch *f, uint64_t size, const uint8_t *p, size_t n)
{
    fq *r = &f->q[0];
    size_t at = 0;
    while (at < n) {
        size_t k = n - at < V2_FILE_CHUNK ? n - at : V2_FILE_CHUNK;
        send_data(s, r, size, r->offset, p + at, k, 0);
        r->offset += k;
        at += k;
    }
    f->tokens -= (double)n;
    s->file_ms = v2s_wall_ms(s->srv);
}

static void pop(struct v2s_ffetch *f)
{
    memmove(&f->q[0], &f->q[1], sizeof f->q[0] * (QUEUE - 1u));
    f->nq--;
}

static void fr_run(job *base)
{
    struct v2s_fread *r = (struct v2s_fread *)base;
    FILE *fp;
    long long mt = 0;
    size_t got;
    if (fs_mtime(r->path, &mt) != 0 || mt != r->mtime || (fp = fopen(r->path, "rb")) == NULL) {
        r->bad = 1;
        return;
    }
    r->data = malloc(r->len ? r->len : 1u);
    if (r->data == NULL || fseek(fp, (long)r->offset, SEEK_SET) != 0) {
        r->bad = 1;
        fclose(fp);
        return;
    }
    got = fread(r->data, 1, r->len, fp);
    if (got != r->len || ferror(fp))
        r->bad = 1;
    if (fseek(fp, 0, SEEK_END) != 0 || ftell(fp) != (long)r->size)
        r->bad = 1;
    fclose(fp);
}

static void fr_done(job *base)
{
    struct v2s_fread *r = (struct v2s_fread *)base;
    v2srv *v = r->v;
    v2s_fac *fc = v != NULL ? v->fac : NULL;
    struct v2s_ffetch *f;
    if (fc != NULL && r->s != NULL && (f = fetch_of(fc, r->s, 0)) != NULL && f->busy == r) {
        f->busy = NULL;
        if (f->nq > 0) {
            if (r->bad) {
                send_data(r->s, &f->q[0], 0, 0, NULL, 0, V2_FILE_NOT_FOUND);
                pop(f);
                fc->next_ms = 0; /* the directory changed: scan again */
            } else {
                send_range(r->s, f, (uint64_t)r->size, r->data, r->len);
                if (f->q[0].offset >= f->q[0].end)
                    pop(f);
            }
        }
        if (f->nq == 0)
            fetch_drop(fc, f);
    }
    free(r->data);
    free(r);
}

void v2s_fac_file_request(v2s_sess *s, const v2_file_request *q)
{
    v2srv *v = s->srv;
    v2s_fac *fc = v->fac;
    static const uint8_t zero[32];
    struct v2s_ffetch *f;
    fq *r;
    uint64_t size;
    const v2s_ffile *x = NULL;
    int manifest = memcmp(q->hash.p, zero, 32) == 0;
    s->file_ms = v2s_wall_ms(v);
    if (fc == NULL || fc->manifest == NULL) {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_FILE_DATA);
        m.u.file_data.req_id = q->req_id;
        m.u.file_data.hash = q->hash;
        m.u.file_data.flags = V2_FILE_NOT_FOUND;
        (void)v2s_send(s, &m);
        return;
    }
    if ((f = fetch_of(fc, s, 1)) == NULL || f->nq >= QUEUE) {
        v2s_error(s, V2_EC_RATE_LIMITED, V2_MSG_FILE_REQUEST, 0, NULL, "Four file requests at a time");
        return;
    }
    r = &f->q[f->nq];
    memset(r, 0, sizeof *r);
    r->req_id = q->req_id;
    if (manifest) {
        memcpy(r->hash, fc->root, 32);
        size = fc->mlen;
        r->manifest = 1;
    } else {
        memcpy(r->hash, q->hash.p, 32);
        if (memcmp(r->hash, fc->root, 32) == 0) {
            size = fc->mlen;
            r->manifest = 1;
        } else if ((x = file_by_hash(fc, r->hash)) != NULL) {
            size = (uint64_t)x->size;
        } else {
            send_data(s, r, 0, 0, NULL, 0, V2_FILE_NOT_FOUND);
            if (f->nq == 0 && f->busy == NULL)
                fetch_drop(fc, f);
            return;
        }
    }
    r->offset = q->offset < size ? q->offset : size;
    r->end = size - r->offset > q->length ? r->offset + q->length : size;
    if (r->offset == r->end) {
        send_data(s, r, size, r->offset, NULL, 0, 0); /* an empty answer at the end */
        if (f->nq == 0 && f->busy == NULL)
            fetch_drop(fc, f);
        return;
    }
    f->nq++;
}

void v2s_fac_pump(v2srv *v)
{
    v2s_fac *fc = v->fac;
    long long now = v2s_wall_ms(v);
    size_t i;
    if (fc == NULL)
        return;
    for (i = 0; i < fc->nfetch;) {
        struct v2s_ffetch *f = &fc->fetch[i];
        v2s_sess *s = f->s;
        fq *r;
        uint32_t n;
        if (f->nq == 0 && f->busy == NULL) {
            fetch_drop(fc, f);
            continue;
        }
        i++;
        if (f->busy != NULL || f->nq == 0 || s->conn == NULL || s->state == VS_CLOSING)
            continue;
        if (now > f->t) {
            f->tokens += (double)(now - f->t) * (RATE_BPS / 1000.0);
            if (f->tokens > RATE_BURST)
                f->tokens = RATE_BURST;
            f->t = now;
        }
        r = &f->q[0];
        n = (uint32_t)(r->end - r->offset < PIECE ? r->end - r->offset : PIECE);
        if (f->tokens < (double)n || tp_conn_stream_pending(s->conn) + n > ROOM)
            continue;
        if (r->manifest) {
            if (memcmp(r->hash, fc->root, 32) != 0) {
                send_data(s, r, 0, 0, NULL, 0, V2_FILE_NOT_FOUND);
                pop(f);
            } else {
                send_range(s, f, fc->mlen, fc->manifest + r->offset, n);
                if (r->offset >= r->end)
                    pop(f);
            }
            continue;
        }
        {
            const v2s_ffile *x = file_by_hash(fc, r->hash);
            struct v2s_fread *j;
            if (x == NULL) {
                send_data(s, r, 0, 0, NULL, 0, V2_FILE_NOT_FOUND);
                pop(f);
                continue;
            }
            if ((j = calloc(1, sizeof *j)) == NULL)
                continue;
            j->base.run = fr_run;
            j->base.done = fr_done;
            j->v = v;
            j->s = s;
            snprintf(j->path, sizeof j->path, "%s/%s", v->cfg.facility_dir, x->path);
            j->size = x->size;
            j->mtime = x->mtime;
            j->offset = r->offset;
            j->len = n;
            f->busy = j;
            if (v->w) {
                workers_submit(v->w, &j->base);
            } else {
                fr_run(&j->base);
                fr_done(&j->base);
            }
        }
    }
}

void v2s_fac_sess_free(v2s_sess *s)
{
    v2s_fac *fc = s->srv->fac;
    struct v2s_ffetch *f;
    if (fc != NULL && (f = fetch_of(fc, s, 0)) != NULL)
        fetch_drop(fc, f);
}

void v2s_fac_stop(v2srv *v)
{
    v2s_fac *fc = v->fac;
    size_t i;
    if (fc == NULL)
        return;
    v2s_auto_stop(v);
    for (i = 0; i < fc->nfetch; i++)
        if (fc->fetch[i].busy != NULL)
            fc->fetch[i].busy->v = NULL; /* its done() only frees it */
    if (fc->job != NULL)
        fc->job->v = NULL;
    free(fc->fetch);
    free(fc->f);
    free(fc->manifest);
    v2s_fmodel_free(fc->m);
    free(fc);
    v->fac = NULL;
}

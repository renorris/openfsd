/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox (sweatbox.h): its files in the store's settings table, all of it
 * on worker threads.
 *
 *   sweatbox.enabled, sweatbox.min_rating   what an administrator set
 *   sweatbox.file.SLOT          about one file: fields between tabs; "" free
 *   sweatbox.data.SLOT.PART     its bytes, at most SB_CHUNK each
 *   sweatbox.run.EDGE.N         a session put away at a stop
 *   sweatbox.rund.EDGE.N.PART   its bytes; those of N are under N or N + RUN_SLOTS
 *
 * The table has no way to delete a row, so files are in numbered slots and not
 * under their names: a deleted one leaves empty rows that the next one takes,
 * and what people type is never part of a key. A file is written to a free
 * slot first and the one it replaces is emptied after that, so there is always
 * a whole one; its digest tells if the parts do not belong together (another
 * server of the group wrote to the same slot at the same time).
 *
 * The library holds openfsd's own format only, whatever was uploaded.
 *
 * A session put away stays in its row when it is brought back: a crash finds it
 * there. The row goes when its session is put away again (the new bytes are
 * written beside the old ones, then the one row that says where they are),
 * when the session is saved in the library because nobody was there any more,
 * and when somebody closes it. What cannot be read, or has no room now, stays
 * where it is. */
#include "v2srv/sweatbox.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "crypto/crypto.h"

#define FILE_KEY "sweatbox.file."
#define DATA_KEY "sweatbox.data."
#define RUN_KEY "sweatbox.run."
#define RUND_KEY "sweatbox.rund."
#define ENABLED_KEY "sweatbox.enabled"
#define RATING_KEY "sweatbox.min_rating"
#define HOME_FLIGHTS 500u /* of a scenario that are looked at to find its airport */
#define MAX_FILES_SHARE 4u   /* of the slots, one account has a quarter at most */
#define STORE_BYTES_PER_S (64.0 * 1024.0) /* an account may write in the long run, */
#define STORE_BYTES_BURST (8.0 * 1024.0 * 1024.0)
#define RUN_MAX (4u * 1024u * 1024u) /* a session put away */
#define RUN_SLOTS 50u /* rows for them: three times as many as can run, for those that cannot be brought back */
#define INDEX_AGAIN_MS 3000u

enum { J_INDEX = 1, J_READ, J_CHECK, J_WRITE, J_REMOVE, J_CONFIG, J_PUT_AWAY, J_BRING_BACK, J_FORGET };

void sb_job_free(sb_job *j)
{
    size_t i;
    if (j == NULL)
        return;
    free(j->text);
    free(j->apt_text);
    if (j->have_apt)
        sbx_apt_free(&j->apt);
    if (j->have_air)
        sbx_air_free(&j->air);
    sbx_issues_free(&j->issues);
    sb_sess_free(j->made);
    free(j->files);
    for (i = 0; i < j->nput; i++) {
        free(j->put[i].head);
        free(j->put[i].text);
        free(j->put[i].apt);
        sb_sess_free(j->put[i].made);
    }
    free(j->put);
    free(j);
}

static sb_job *job_new(const sbox *b, uint8_t what)
{
    sb_job *j = calloc(1, sizeof *j);
    if (j == NULL)
        return NULL;
    j->what = what;
    j->edge = b->v->cfg.edge_id;
    j->seed = (uint64_t)v2s_unix_ms(b->v) + b->next_id;
    j->max_aircraft = b->v->cfg.sweatbox_aircraft;
    j->on = j->min_rating = -1;
    sbx_issues_init(&j->issues);
    return j;
}

/* ---- names ------------------------------------------------------------------------ */

const char *sb_kind_name(int kind)
{
    return kind == V2_SBX_F_AIRPORT ? "airport" : kind == V2_SBX_F_SCENARIO ? "scenario" : "saved session";
}

int sb_kind_of(const char *w, size_t n)
{
    if (sb_same_n(w, "airport", n) || sb_same_n(w, "airports", n))
        return V2_SBX_F_AIRPORT;
    if (sb_same_n(w, "scenario", n) || sb_same_n(w, "scenarios", n))
        return V2_SBX_F_SCENARIO;
    if (sb_same_n(w, "saved", n))
        return V2_SBX_F_SAVED;
    return 0;
}

int sb_lib_name(slice s, char out[V2_SBX_FILENAME_MAX + 1])
{
    static const char *const ext[] = {SBX_AIRPORT_EXT, SBX_SCENARIO_EXT, ".apt", ".air", ".json"};
    size_t i;
    while (s.n > 0 && s.p[0] == ' ')
        s = slice_drop(s, 1);
    while (s.n > 0 && s.p[s.n - 1u] == ' ')
        s.n--;
    for (i = 0; i < sizeof ext / sizeof ext[0]; i++) {
        size_t k = strlen(ext[i]);
        if (s.n > k && sb_same_n(s.p + s.n - k, ext[i], k)) {
            s.n -= k;
            break;
        }
    }
    if (!v2_sbx_filename_ok(s))
        return -1;
    memcpy(out, s.p, s.n);
    out[s.n] = '\0';
    return 0;
}

sb_file *sb_lib_find(sbox *b, int kind, const char *name)
{
    size_t i;
    for (i = 0; i < SB_SLOTS; i++)
        if (b->files[i].used == 1 && b->files[i].kind == kind && sb_same(b->files[i].name, name))
            return &b->files[i];
    return NULL;
}

int sb_lib_mine(const sb_client *c, const sb_file *f)
{
    return c->max_rating >= SB_ADMIN || (f->cid > 0 && f->cid == c->cid);
}

size_t sb_lib_count(const sbox *b, size_t *bytes)
{
    size_t i, n = 0;
    *bytes = 0;
    for (i = 0; i < SB_SLOTS; i++)
        if (b->files[i].used == 1) {
            n++;
            *bytes += b->files[i].size;
        }
    return n;
}

/* ---- rows (on a worker) ------------------------------------------------------------- */

static void key_num(char *key, size_t cap, unsigned long long v, unsigned digits)
{
    size_t n = strlen(key), i;
    char d[24];
    for (i = 0; i < digits && i < sizeof d - 1u; i++, v /= 10u)
        d[digits - 1u - i] = (char)('0' + v % 10u);
    d[digits] = '\0';
    v2s_strcpy(key + n, cap - n, d);
}

/* "sweatbox.data.0012." */
static void data_prefix(char *key, size_t cap, const char *base, unsigned a, int have_b, unsigned b)
{
    v2s_strcpy(key, cap, base);
    key_num(key, cap, a, have_b ? 5u : 4u);
    v2s_strcpy(key + strlen(key), cap - strlen(key), ".");
    if (have_b) {
        key_num(key, cap, b, 2);
        v2s_strcpy(key + strlen(key), cap - strlen(key), ".");
    }
}

typedef struct {
    size_t parts, empty_from; /* rows there; rows from this one on are to be emptied */
    store *db;
    buf *out;
    int bad;
} rows;

static void on_part(void *ctx, const char *key, const char *value)
{
    rows *r = ctx;
    (void)key;
    r->parts++;
    buf_puts(r->out, value);
}

/* The bytes under a prefix: *out malloc'd, or NULL with -1. */
static int rows_read(store *db, const char *prefix, size_t max, char **out, size_t *n)
{
    rows r;
    buf b;
    memset(&r, 0, sizeof r);
    buf_init(&b, max);
    r.out = &b;
    *out = NULL;
    *n = 0;
    if (store_config_prefix(db, prefix, on_part, &r) != 0 || b.err || b.len == 0) {
        buf_free(&b);
        return -1;
    }
    *out = b.p;
    *n = b.len;
    return 0;
}

/* Bytes into rows prefix0000, prefix0001..., cut at characters: a value is
 * text for every store. *parts: how many. */
static int rows_write(store *db, const char *prefix, const char *p, size_t n, size_t *parts)
{
    char key[64], val[SB_CHUNK + 1];
    *parts = 0;
    while (n > 0) {
        size_t k = n < SB_CHUNK ? n : SB_CHUNK;
        if (k < n)
            while (k > 0 && ((unsigned char)p[k] & 0xC0u) == 0x80u)
                k--;
        if (k == 0 || *parts >= 10000u)
            return -1;
        memcpy(val, p, k);
        val[k] = '\0';
        v2s_strcpy(key, sizeof key, prefix);
        key_num(key, sizeof key, *parts, 4);
        if (store_config_set(db, key, val) != 0)
            return -1;
        ++*parts;
        p += k;
        n -= k;
    }
    return 0;
}

static int rows_clear(store *db, const char *prefix, size_t from, size_t to)
{
    char key[64];
    int rc = 0;
    for (; from < to; from++) {
        v2s_strcpy(key, sizeof key, prefix);
        key_num(key, sizeof key, from, 4);
        if (store_config_set(db, key, "") != 0)
            rc = -1;
    }
    return rc;
}

static void count_full(void *ctx, const char *key, const char *value)
{
    rows *r = ctx;
    (void)key;
    if (*value != '\0')
        r->parts++;
}

static void digest_of(const char *p, size_t n, char out[17])
{
    unsigned char d[32];
    static const char hex[] = "0123456789abcdef";
    size_t i;
    sha256(p, n, d);
    for (i = 0; i < 8; i++) {
        out[2u * i] = hex[d[i] >> 4];
        out[2u * i + 1u] = hex[d[i] & 15u];
    }
    out[16] = '\0';
}

/* Only text, as the stores want it: UTF-8 without NUL. */
static int is_text(const char *p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        size_t k = i;
        while (k < n && p[k] != '\n' && p[k] != '\r' && p[k] != '\t')
            k++;
        if (!v2_text_valid(slice_make(p + i, k - i)))
            return 0;
        i = k + 1u;
    }
    return 1;
}

/* About a file: "1 kind name icao cid owner size aircraft changed parts digest". */
static void meta_write(const sb_file *f, char *out, size_t cap)
{
    sb_text t;
    sbt_init(&t);
    sbt_cat(&t, "1\t", (const char *)NULL);
    sbt_num(&t, f->kind);
    sbt_cat(&t, "\t", f->name, "\t", f->icao, "\t", (const char *)NULL);
    sbt_num(&t, f->cid);
    sbt_cat(&t, "\t", f->owner, "\t", (const char *)NULL);
    sbt_num(&t, (long long)f->size);
    sbt_cat(&t, "\t", (const char *)NULL);
    sbt_num(&t, (long long)f->aircraft);
    sbt_cat(&t, "\t", (const char *)NULL);
    sbt_num(&t, f->changed);
    sbt_cat(&t, "\t", (const char *)NULL);
    sbt_num(&t, (long long)f->chunks);
    sbt_cat(&t, "\t", f->digest, (const char *)NULL);
    v2s_strcpy(out, cap, t.s);
}

static slice next_field(slice *rest)
{
    const char *tab = memchr(rest->p, '\t', rest->n);
    slice f = slice_make(rest->p, tab ? (size_t)(tab - rest->p) : rest->n);
    *rest = slice_drop(*rest, f.n + (tab ? 1u : 0u));
    return f;
}

static int copy_field(char *dst, size_t cap, slice f)
{
    if (f.n >= cap || !v2_text_valid(f))
        return -1;
    memcpy(dst, f.p, f.n);
    dst[f.n] = '\0';
    return 0;
}

static int meta_read(const char *value, sb_file *f)
{
    slice r = slice_cstr(value), name;
    int kind, cid, size, aircraft, chunks;
    memset(f, 0, sizeof *f);
    if (!slice_eq_cstr(next_field(&r), "1") || slice_to_int(next_field(&r), 1, 3, &kind) != 0)
        return -1;
    name = next_field(&r);
    if (!v2_sbx_filename_ok(name) || copy_field(f->name, sizeof f->name, name) != 0 ||
        copy_field(f->icao, sizeof f->icao, next_field(&r)) != 0 ||
        slice_to_int(next_field(&r), 0, 0x7fffffff, &cid) != 0 ||
        copy_field(f->owner, sizeof f->owner, next_field(&r)) != 0 ||
        slice_to_int(next_field(&r), 1, (int)V2_SBX_FILE_MAX, &size) != 0 ||
        slice_to_int(next_field(&r), 0, 100000, &aircraft) != 0) /* the file's, not the session's */
        return -1;
    {
        int64_t t;
        if (slice_to_i64(next_field(&r), &t) != 0)
            return -1;
        f->changed = t;
    }
    if (slice_to_int(next_field(&r), 1, 10000, &chunks) != 0 ||
        copy_field(f->digest, sizeof f->digest, next_field(&r)) != 0)
        return -1;
    f->kind = (uint8_t)kind;
    f->cid = cid;
    f->size = (uint32_t)size;
    f->aircraft = (uint32_t)aircraft;
    f->chunks = (uint32_t)chunks;
    f->used = 1;
    return 0;
}

static void slot_key(char *key, size_t cap, unsigned slot)
{
    v2s_strcpy(key, cap, FILE_KEY);
    key_num(key, cap, slot, 4);
}

static void slot_empty(store *db, const sb_file *f)
{
    char key[64];
    slot_key(key, sizeof key, f->slot);
    (void)store_config_set(db, key, "");
    data_prefix(key, sizeof key, DATA_KEY, f->slot, 0, 0);
    (void)rows_clear(db, key, 0, f->chunks);
}

static int file_read(store *db, const sb_file *f, char **p, size_t *n, char *err, size_t cap)
{
    char key[64], digest[17];
    data_prefix(key, sizeof key, DATA_KEY, f->slot, 0, 0);
    if (rows_read(db, key, V2_SBX_FILE_MAX + 1u, p, n) != 0) {
        v2s_strcpy(err, cap, "The store cannot be read now. Try again in a moment.");
        return -1;
    }
    digest_of(*p, *n, digest);
    if (*n != f->size || strcmp(digest, f->digest) != 0) {
        free(*p);
        *p = NULL;
        v2s_strcpy(err, cap, "The file in the store is damaged, or was replaced just now. "
                             "Try again, or store it anew.");
        return -1;
    }
    return 0;
}

/* ---- the jobs --------------------------------------------------------------------------- */

static void on_index(void *ctx, const char *key, const char *value)
{
    sb_job *j = ctx;
    size_t n = strlen(FILE_KEY);
    int slot;
    sb_file f;
    if (*value == '\0' || slice_to_int(slice_cstr(key + n), 0, (int)SB_SLOTS - 1, &slot) != 0 ||
        meta_read(value, &f) != 0)
        return;
    f.slot = (uint16_t)slot;
    j->files[slot] = f;
}

static void run_index(sb_job *j, store *db)
{
    char v[32];
    int rc, x;
    j->files = calloc(SB_SLOTS, sizeof *j->files);
    if (j->files == NULL || store_config_prefix(db, FILE_KEY, on_index, j) != 0) {
        j->rc = -1;
        return;
    }
    rc = store_config_get(db, ENABLED_KEY, v, sizeof v);
    if (rc < 0)
        j->rc = -1;
    else if (rc == 0)
        j->on = strcmp(v, "1") == 0;
    rc = store_config_get(db, RATING_KEY, v, sizeof v);
    if (rc < 0)
        j->rc = -1;
    else if (rc == 0 && slice_to_int(slice_cstr(v), 1, SB_ADMIN, &x) == 0)
        j->min_rating = x;
}

/* Reads j->text as what j->kind is; j->rc and j->err. */
static void parse(sb_job *j)
{
    slice t = slice_make(j->text, j->n);
    j->rc = -1;
    if (j->kind == V2_SBX_F_AIRPORT) {
        if (sbx_airport_read(t, &j->apt, &j->issues, &j->fmt) != 0)
            return;
        j->have_apt = 1;
    } else {
        if (sbx_scenario_read(t, &j->air, &j->issues, &j->fmt) != 0)
            return;
        j->have_air = 1;
    }
    j->rc = 0;
}

static void first_issue(sb_job *j, const char *otherwise)
{
    size_t i;
    sb_text t;
    sbt_init(&t);
    for (i = 0; i < j->issues.n && j->issues.v[i].severity != SBX_ERROR; i++) {
    }
    if (i < j->issues.n) {
        if (j->issues.v[i].line > 0) {
            sbt_cat(&t, "Line ", (const char *)NULL);
            sbt_num(&t, j->issues.v[i].line);
            sbt_cat(&t, ": ", (const char *)NULL);
        }
        sbt_cat(&t, j->issues.v[i].text, (const char *)NULL);
    } else {
        sbt_cat(&t, otherwise, (const char *)NULL);
    }
    v2s_strcpy(j->err, sizeof j->err, t.s);
}

/* An airport as its file: *p malloc'd, or NULL. */
static void apt_file(const sbx_apt *a, char **p, size_t *n)
{
    buf out;
    buf_init(&out, V2_SBX_FILE_MAX);
    if (a == NULL || sbx_airport_write(a, &out) != 0 || out.err || out.len == 0) {
        buf_free(&out);
        *p = NULL;
        *n = 0;
        return;
    }
    *p = out.p;
    *n = out.len;
}

/* The airport, worked out here in a simulation of its own: the loop only moves
 * it into the session's (sbx_sim_take_airport). A made-up one within the size
 * limit takes a second. */
static void ready_airport(sb_job *j, const char *text, size_t n, const sbx_apt *own)
{
    j->rc = -1;
    if ((j->made = sb_sess_make(j->seed, j->max_aircraft)) == NULL)
        v2s_strcpy(j->err, sizeof j->err, "The server is out of memory.");
    else if (text != NULL ? sbx_sim_set_airport_file(j->made->sim, slice_make(text, n), j->err, sizeof j->err) == 0
                          : sbx_sim_set_airport(j->made->sim, own, j->err, sizeof j->err) == 0)
        j->rc = 0;
    else if (j->err[0] == '\0')
        v2s_strcpy(j->err, sizeof j->err, "This airport cannot be used.");
}

static void run_read(sb_job *j, store *db)
{
    if (j->have_air) { /* the airport for a scenario that is read already */
        if (file_read(db, &j->old, &j->apt_text, &j->apt_n, j->err, sizeof j->err) != 0)
            j->rc = -1;
        else
            ready_airport(j, j->apt_text, j->apt_n, NULL);
        return;
    }
    if (file_read(db, &j->f, &j->text, &j->n, j->err, sizeof j->err) != 0) {
        j->rc = -1;
        return;
    }
    if (j->why == SB_FOR_AIRPORT) {
        ready_airport(j, j->text, j->n, NULL);
    } else if (j->why == SB_FOR_SCENARIO) {
        parse(j);
        if (j->rc != 0) {
            first_issue(j, "The file in the store cannot be read.");
        } else if (j->air.own_airport != NULL) {
            apt_file(j->air.own_airport, &j->apt_text, &j->apt_n);
            ready_airport(j, j->apt_text, j->apt_n, j->air.own_airport);
        }
    } else if (j->why == SB_FOR_RESUME) {
        j->made = sb_sess_make(j->seed, j->max_aircraft);
        if (j->made == NULL || sbx_sim_load(j->made->sim, slice_make(j->text, j->n), j->err, sizeof j->err) != 0) {
            if (j->err[0] == '\0')
                v2s_strcpy(j->err, sizeof j->err, "The saved session cannot be read.");
            j->rc = -1;
        } else {
            apt_file(sbx_sim_airport(j->made->sim), &j->apt_text, &j->apt_n);
        }
    }
}

/* The airport of the library that most flights of a scenario go from or to. */
typedef struct {
    const sbx_air *air;
    sb_file best;
    size_t flights;
} home;

static void on_home(void *ctx, const char *key, const char *value)
{
    home *h = ctx;
    size_t n = strlen(FILE_KEY), i, k = 0;
    int slot;
    sb_file f;
    if (*value == '\0' || slice_to_int(slice_cstr(key + n), 0, (int)SB_SLOTS - 1, &slot) != 0 ||
        meta_read(value, &f) != 0 || f.kind != V2_SBX_F_AIRPORT || f.icao[0] == '\0')
        return;
    for (i = 0; i < h->air->n && i < HOME_FLIGHTS; i++) {
        const sbx_acdef *d = &h->air->e[i].ac;
        k += h->air->e[i].is_ac && (sb_same(d->dep, f.icao) || sb_same(d->arr, f.icao));
    }
    if (k > h->flights) {
        f.slot = (uint16_t)slot;
        h->best = f;
        h->flights = k;
    }
}

/* An upload: read it in any format, and write openfsd's. */
static void run_check(sb_job *j, store *db)
{
    static const char *const an[] = {"no file of the sweatbox", "an airport", "a scenario", "an airport", "a scenario"};
    sbx_format fmt = sbx_format_of(slice_make(j->text, j->n));
    int airport = fmt == SBX_FMT_AIRPORT || fmt == SBX_FMT_APT;
    sb_text t;
    buf out;
    j->fmt = fmt;
    if (fmt == SBX_FMT_UNKNOWN || airport != (j->kind == V2_SBX_F_AIRPORT)) {
        sbt_init(&t);
        sbt_cat(&t, "Not stored: this is ", an[fmt], ", not ",
                j->kind == V2_SBX_F_AIRPORT ? "an airport" : "a scenario", ".", (const char *)NULL);
        v2s_strcpy(j->err, sizeof j->err, t.s);
        j->rc = -1;
        return;
    }
    parse(j);
    if (j->rc != 0) {
        first_issue(j, "The file cannot be read.");
        return;
    }
    /* What it is about, for the list. */
    if (j->have_apt) {
        v2s_strcpy(j->f.icao, sizeof j->f.icao, j->apt.icao);
    } else {
        v2s_strcpy(j->f.icao, sizeof j->f.icao, j->air.airport[0] ? j->air.airport
                                                : j->air.own_airport ? j->air.own_airport->icao : "");
        j->f.aircraft = (uint32_t)sbx_air_count(&j->air);
        if (fmt == SBX_FMT_AIR && j->old.used != 1) {
            home h;
            memset(&h, 0, sizeof h);
            h.air = &j->air;
            if (store_config_prefix(db, FILE_KEY, on_home, &h) == 0 && h.flights > 0)
                j->old = h.best;
        }
        if (fmt == SBX_FMT_AIR && j->old.used == 1) { /* the airport it seems to be for */
            char *p = NULL;
            size_t n;
            sbx_apt a;
            char why[200];
            if (file_read(db, &j->old, &p, &n, why, sizeof why) == 0 &&
                sbx_airport_read(slice_make(p, n), &a, NULL, NULL) == 0) {
                j->named = sbx_scenario_name_places(&j->air, &a);
                if (j->f.icao[0] == '\0') /* some place of this airport was named: so it is for it */
                    v2s_strcpy(j->f.icao, sizeof j->f.icao, j->air.airport);
                sbx_apt_free(&a);
            }
            free(p);
        }
    }
    buf_init(&out, V2_SBX_FILE_MAX);
    if ((j->have_apt ? sbx_airport_write(&j->apt, &out) : sbx_scenario_write(&j->air, &out)) != 0 || out.err ||
        out.len == 0) {
        buf_free(&out);
        v2s_strcpy(j->err, sizeof j->err, "Not stored: it is larger than 1 MB in openfsd's format.");
        j->rc = -1;
        return;
    }
    free(j->text);
    j->text = out.p;
    j->n = out.len;
    if (!is_text(j->text, j->n)) {
        v2s_strcpy(j->err, sizeof j->err, "Not stored: it holds characters that are no text.");
        j->rc = -1;
    }
}

static void run_write(sb_job *j, store *db)
{
    char key[64], meta[256];
    size_t parts = 0;
    rows r;
    digest_of(j->text, j->n, j->f.digest);
    j->f.size = (uint32_t)j->n;
    data_prefix(key, sizeof key, DATA_KEY, j->f.slot, 0, 0);
    memset(&r, 0, sizeof r);
    /* Rows of a file that was here and longer would come after this one's. */
    if (store_config_prefix(db, key, count_full, &r) != 0 || rows_write(db, key, j->text, j->n, &parts) != 0 ||
        rows_clear(db, key, parts, r.parts) != 0) {
        (void)rows_clear(db, key, 0, parts);
        goto failed;
    }
    j->f.chunks = (uint32_t)parts;
    meta_write(&j->f, meta, sizeof meta);
    slot_key(key, sizeof key, j->f.slot);
    if (store_config_set(db, key, meta) != 0) {
        slot_empty(db, &j->f);
        goto failed;
    }
    if (j->old.used)
        slot_empty(db, &j->old);
    return;
failed:
    v2s_strcpy(j->err, sizeof j->err, "Not stored: the store cannot be written now.");
    j->rc = -1;
}

/* The rows of sessions put away. */
typedef struct {
    uint8_t area[RUN_SLOTS]; /* 0 free, 1 or 2: where its bytes are, 3 something else */
    char *head[RUN_SLOTS];   /* with want */
    int want, bad;
} kept;

static void run_prefix(char *key, size_t cap, unsigned edge)
{
    v2s_strcpy(key, cap, RUN_KEY);
    key_num(key, cap, edge, 5);
    v2s_strcpy(key + strlen(key), cap - strlen(key), ".");
}

static void run_key(char *key, size_t cap, unsigned edge, unsigned slot)
{
    run_prefix(key, cap, edge);
    key_num(key, cap, slot, 2);
}

static void run_bytes(char *key, size_t cap, unsigned edge, unsigned slot, unsigned area)
{
    data_prefix(key, cap, RUND_KEY, edge, 1, slot + (area - 1u) * RUN_SLOTS);
}

static void on_kept(void *ctx, const char *key, const char *value)
{
    kept *k = ctx;
    size_t n = strlen(key);
    int slot;
    if (*value == '\0' || n != sizeof RUN_KEY - 1u + 8u ||
        slice_to_int(slice_make(key + n - 2u, 2), 0, 99, &slot) != 0 || slot >= (int)RUN_SLOTS)
        return;
    k->area[slot] = value[0] >= '1' && value[0] <= '2' && value[1] == '\t' ? (uint8_t)(value[0] - '0') : 3;
    if (!k->want)
        return;
    n = strlen(value) + 1u;
    if ((k->head[slot] = malloc(n)) == NULL)
        k->bad = 1;
    else
        memcpy(k->head[slot], value, n);
}

/* What rows there are; -1: the store cannot be read, which is not the same as
 * none. The heads, if wanted, are the caller's to free, also then. */
static int kept_read(store *db, unsigned edge, int want, kept *k)
{
    char key[64];
    memset(k, 0, sizeof *k);
    k->want = want;
    run_prefix(key, sizeof key, edge);
    return store_config_prefix(db, key, on_kept, k) != 0 || k->bad ? -1 : 0;
}

/* Bytes that nothing points to (any more). */
static int run_bytes_clear(store *db, unsigned edge, unsigned slot, unsigned area, size_t from)
{
    char data[64];
    rows r;
    memset(&r, 0, sizeof r);
    run_bytes(data, sizeof data, edge, slot, area);
    if (store_config_prefix(db, data, count_full, &r) != 0)
        return -1;
    return from < r.parts ? rows_clear(db, data, from, r.parts) : 0;
}

static int put_one(store *db, unsigned edge, kept *k, struct sb_put *q)
{
    char key[64], data[64];
    unsigned slot, was, area;
    size_t parts = 0;
    if (q->slot >= 0) {
        slot = (unsigned)q->slot;
    } else {
        for (slot = 0; slot < RUN_SLOTS && k->area[slot] != 0; slot++) {
        }
        if (slot == RUN_SLOTS)
            return -1;
    }
    was = k->area[slot];
    area = was == 1 ? 2 : 1;
    run_bytes(data, sizeof data, edge, slot, area);
    run_key(key, sizeof key, edge, slot);
    q->head[0] = (char)('0' + area);
    if (rows_write(db, data, q->text, q->n, &parts) != 0 || run_bytes_clear(db, edge, slot, area, parts) != 0 ||
        store_config_set(db, key, q->head) != 0)
        return -1; /* the one before it, if any, is as it was */
    q->slot = (int)slot;
    k->area[slot] = (uint8_t)area;
    if (was == 1 || was == 2)
        (void)run_bytes_clear(db, edge, slot, was, 0);
    return 0;
}

static void run_put_away(sb_job *j, store *db)
{
    kept k;
    size_t i;
    int readable = kept_read(db, j->edge, 0, &k) == 0;
    for (i = 0; i < j->nput; i++)
        if (!readable || put_one(db, j->edge, &k, &j->put[i]) != 0)
            j->put[i].rc = -1;
}

/* A row that is no longer wanted. */
static void run_forget(sb_job *j, store *db)
{
    char key[64];
    kept k;
    if (kept_read(db, j->edge, 0, &k) != 0) {
        j->rc = -1;
        return;
    }
    run_key(key, sizeof key, j->edge, j->slot);
    if (store_config_set(db, key, "") != 0)
        j->rc = -1;
    else if (k.area[j->slot] == 1 || k.area[j->slot] == 2)
        (void)run_bytes_clear(db, j->edge, j->slot, k.area[j->slot], 0);
}

static int head_read(const char *head, sb_sess *ss)
{
    slice r = slice_cstr(head);
    int khz, cid;
    (void)next_field(&r); /* where its bytes are */
    if (copy_field(ss->name, sizeof ss->name, next_field(&r)) != 0 ||
        copy_field(ss->owner, sizeof ss->owner, next_field(&r)) != 0 ||
        slice_to_int(next_field(&r), 0, 0x7fffffff, &ss->owner_cid) != 0 ||
        slice_to_int(next_field(&r), 100000, 199999, &khz) != 0 ||
        copy_field(ss->airport, sizeof ss->airport, next_field(&r)) != 0)
        return -1;
    ss->khz = (uint32_t)khz;
    while (r.n > 0 && ss->nallowed < SB_MAX_ALLOWED && slice_to_int(next_field(&r), 1, 0x7fffffff, &cid) == 0)
        ss->allowed[ss->nallowed++] = cid;
    return 0;
}

/* One of them read: q->made, or why not in q->err. */
static void bring_one(sb_job *j, store *db, struct sb_put *q, unsigned area)
{
    char data[64];
    sb_sess *ss = NULL;
    if (area > 2) {
        v2s_strcpy(q->err, sizeof q->err, "it was written by another version");
        return;
    }
    run_bytes(data, sizeof data, j->edge, (unsigned)q->slot, area);
    if (rows_read(db, data, RUN_MAX, &q->text, &q->n) != 0) {
        v2s_strcpy(q->err, sizeof q->err, "its bytes cannot be read");
    } else if ((ss = sb_sess_make(j->seed + (unsigned)q->slot, j->max_aircraft)) == NULL) {
        v2s_strcpy(q->err, sizeof q->err, "there is no memory for it");
    } else if (head_read(q->head, ss) != 0) {
        v2s_strcpy(q->err, sizeof q->err, "it is damaged");
    } else if (sbx_sim_load(ss->sim, slice_make(q->text, q->n), q->err, sizeof q->err) != 0) {
        if (q->err[0] == '\0')
            v2s_strcpy(q->err, sizeof q->err, "it is damaged");
    } else {
        q->made = ss;
        sbx_sim_set_paused(ss->sim, 1);
        apt_file(sbx_sim_airport(ss->sim), &q->apt, &q->apt_n);
        ss = NULL;
    }
    sb_sess_free(ss);
    free(q->text);
    q->text = NULL;
}

static void run_bring_back(sb_job *j, store *db)
{
    unsigned i, made = 0;
    kept k;
    if (kept_read(db, j->edge, 1, &k) != 0 || (j->put = calloc(RUN_SLOTS, sizeof *j->put)) == NULL) {
        for (i = 0; i < RUN_SLOTS; i++)
            free(k.head[i]);
        j->rc = -1;
        return;
    }
    for (i = 0; i < RUN_SLOTS; i++) {
        struct sb_put *q = &j->put[j->nput];
        if (k.area[i] == 0)
            continue;
        j->nput++;
        q->slot = (int)i;
        q->head = k.head[i];
        if (made >= j->max_sessions)
            v2s_strcpy(q->err, sizeof q->err, "there is no room for more sessions");
        else
            bring_one(j, db, q, k.area[i]);
        made += q->made != NULL;
    }
}

static void job_run(v2s_job *vj)
{
    sb_job *j = (sb_job *)vj;
    store *db = v2s_db(vj->v);
    if (db == NULL) {
        j->rc = -1;
        v2s_strcpy(j->err, sizeof j->err, "This server has no store.");
        return;
    }
    switch (j->what) {
    case J_INDEX: run_index(j, db); break;
    case J_READ: run_read(j, db); break;
    case J_CHECK: run_check(j, db); break;
    case J_WRITE: run_write(j, db); break;
    case J_REMOVE: slot_empty(db, &j->old); break;
    case J_CONFIG:
        if (store_config_set(db, j->key, j->value) != 0) {
            j->rc = -1;
            v2s_strcpy(j->err, sizeof j->err, "The setting cannot be stored now.");
        }
        break;
    case J_PUT_AWAY: run_put_away(j, db); break;
    case J_BRING_BACK: run_bring_back(j, db); break;
    case J_FORGET: run_forget(j, db); break;
    default: break;
    }
}

/* ---- on the loop: what became of them --------------------------------------------------------- */

static void job_done(v2s_job *vj);

static void submit(sbox *b, sb_job *j)
{
    j->j.run = job_run;
    j->j.done = job_done;
    v2s_submit(b->v, &j->j);
}

/* Jobs one after another: at most one worker is taken. */
static void submit_to(sbox *b, sb_lane *l, sb_job *j)
{
    j->next = NULL;
    if (l->busy && !b->v->stopping) {
        if (l->last)
            l->last->next = j;
        else
            l->first = j;
        l->last = j;
        return;
    }
    l->busy = 1;
    submit(b, j);
}

static void next_of(sbox *b, sb_lane *l)
{
    sb_job *j = l->first;
    l->busy = 0;
    if (j == NULL)
        return;
    if ((l->first = j->next) == NULL)
        l->last = NULL;
    submit_to(b, l, j);
}

static void submit_write(sbox *b, sb_job *j) { submit_to(b, &b->writes, j); }
static void next_write(sbox *b) { next_of(b, &b->writes); }

static int same_file(const sb_file *a, const sb_file *b)
{
    return a->kind == b->kind && strcmp(a->name, b->name) == 0 && strcmp(a->digest, b->digest) == 0 &&
           a->changed == b->changed && a->cid == b->cid && a->chunks == b->chunks && strcmp(a->icao, b->icao) == 0;
}

static void file_gone(sbox *b, sb_file *f)
{
    uint8_t kind = f->kind;
    char name[V2_SBX_FILENAME_MAX + 1];
    v2s_strcpy(name, sizeof name, f->name);
    memset(f, 0, sizeof *f);
    if (sb_lib_find(b, kind, name) == NULL)
        sb_gone(&b->gone, ++b->seq, V2_SBX_K_FILE_GONE, 0, kind, name);
}

static void index_done(sbox *b, sb_job *j)
{
    size_t i, k;
    b->index_job = 0;
    if (j->rc != 0) {
        if (!b->ready)
            log_warn("sweatbox: the store cannot be read: trying again");
        b->index_again = 1;
        b->next_index = b->v->now_ms + INDEX_AGAIN_MS;
        return;
    }
    /* Two of one name (a stop between storing the new one and emptying the
     * old one, or two servers at once): the newer one counts. */
    for (i = 0; i < SB_SLOTS; i++)
        for (k = i + 1u; j->files[i].used && k < SB_SLOTS; k++)
            if (j->files[k].used && j->files[k].kind == j->files[i].kind &&
                sb_same(j->files[k].name, j->files[i].name)) {
                if (j->files[k].changed > j->files[i].changed) {
                    j->files[i].used = 0;
                    break;
                }
                j->files[k].used = 0;
            }
    if (!b->writes.busy) /* else what is being written now would be lost sight of: again later */
        for (i = 0; i < SB_SLOTS; i++) {
            sb_file *f = &b->files[i];
            if (f->used == 2 || (f->used == j->files[i].used && (!f->used || same_file(f, &j->files[i]))))
                continue;
            if (f->used == 1 &&
                !(j->files[i].used && j->files[i].kind == f->kind && strcmp(j->files[i].name, f->name) == 0))
                file_gone(b, f);
            if (j->files[i].used) {
                *f = j->files[i];
                f->chg = ++b->seq;
            }
        }
    else
        b->index_again = 1;
    if (j->min_rating > 0)
        sb_set_rating(b, j->min_rating);
    if (!b->ready) {
        b->stored_on = j->on == 1;
        sb_started(b);
    } else if (j->on >= 0) {
        (void)sb_switch(b, j->on);
    }
}

void sb_lib_index(sbox *b)
{
    sb_job *j;
    b->index_again = 0;
    b->next_index = b->v->now_ms + INDEX_AGAIN_MS;
    if (b->index_job || (j = job_new(b, J_INDEX)) == NULL)
        return;
    b->index_job = 1;
    submit(b, j);
}

static void up_line(sbox *b, sb_client *c, uint32_t id, int kind, const char *text)
{
    sb_ask a;
    if (c == NULL)
        return;
    memset(&a, 0, sizeof a);
    a.way = SB_WAY_V2;
    a.id = id;
    sb_reply(b, c, &a, kind, 0, text);
}

/* What was read, for the one who sent it: a few lines. */
static void report(sbox *b, sb_client *c, const sb_job *j)
{
    static const char *const as[] = {"", "openfsd's airport format", "openfsd's scenario format",
                                     "a TWRTrainer airport (.apt)", "a TWRTrainer scenario (.air)"};
    sb_text t;
    size_t i, shown = 0;
    sbt_init(&t);
    sbt_cat(&t, "Read as ", as[j->fmt], (const char *)NULL);
    if (j->fmt == SBX_FMT_APT || j->fmt == SBX_FMT_AIR)
        sbt_cat(&t, ", kept in openfsd's format", (const char *)NULL);
    if (j->named > 0) {
        sbt_cat(&t, "; ", (const char *)NULL);
        sbt_num(&t, j->named);
        sbt_cat(&t, " aircraft are now on a stand or final by name", (const char *)NULL);
    }
    sbt_cat(&t, ".", (const char *)NULL);
    up_line(b, c, j->id, V2_SBX_R_LINE, t.s);
    for (i = 0; i < j->issues.n && shown < 5u; i++) {
        const sbx_issue *x = &j->issues.v[i];
        if (x->severity == SBX_INFO)
            continue;
        sbt_init(&t);
        if (x->line > 0) {
            sbt_cat(&t, "Line ", (const char *)NULL);
            sbt_num(&t, x->line);
            sbt_cat(&t, ": ", (const char *)NULL);
        }
        sbt_cat(&t, x->text, (const char *)NULL);
        up_line(b, c, j->id, V2_SBX_R_LINE, t.s);
        shown++;
    }
    if ((size_t)(j->issues.errors + j->issues.warnings) > shown) {
        sbt_init(&t);
        sbt_cat(&t, "and ", (const char *)NULL);
        sbt_num(&t, j->issues.errors + j->issues.warnings - (long long)shown);
        sbt_cat(&t, " more.", (const char *)NULL);
        up_line(b, c, j->id, V2_SBX_R_LINE, t.s);
    }
}

/* Room for a file of n bytes in place of old: 0 and a slot, or why not. */
static int make_room(sbox *b, int cid, int admin, const sb_file *old, size_t n, unsigned *slot, char *err, size_t cap)
{
    size_t total = 0, own = 0, files = 0, max = (size_t)b->v->cfg.sweatbox_lib_mb * 1024u * 1024u, i;
    unsigned nfree = 0, pick;
    uint32_t r = 0;
    for (i = 0; i < SB_SLOTS; i++) {
        const sb_file *f = &b->files[i];
        if (!f->used) {
            nfree++;
            continue;
        }
        if (f == old)
            continue;
        total += f->size;
        if (f->cid == cid) {
            own += f->size;
            files++;
        }
    }
    if (total + n > max || nfree == 0) {
        v2s_strcpy(err, cap, "Not stored: the server's space for sweatbox files is full.");
        return -1;
    }
    if (!admin && (own + n > max / 8u || files >= SB_SLOTS / MAX_FILES_SHARE)) {
        v2s_strcpy(err, cap, "Not stored: your files have reached your share of the server's space. "
                             "Delete some first.");
        return -1;
    }
    /* Not simply the first one: servers of a group that store at the same time
     * should not both take it. */
    if (b->v->cfg.random)
        b->v->cfg.random(b->v->cfg.random_ud, &r, sizeof r);
    else
        (void)crypto_random(&r, sizeof r);
    pick = r % nfree;
    for (i = 0; i < SB_SLOTS; i++)
        if (!b->files[i].used && pick-- == 0) {
            *slot = (unsigned)i;
            return 0;
        }
    return -1;
}

/* May this much be written now? */
static int store_allowance(sbox *b, sb_client *c, size_t n)
{
    long long now = v2s_wall_ms(b->v);
    c->store_bytes += (double)(now - c->store_t) * STORE_BYTES_PER_S / 1000.0;
    c->store_t = now;
    if (c->store_bytes > STORE_BYTES_BURST)
        c->store_bytes = STORE_BYTES_BURST;
    if (c->store_bytes < (double)n)
        return 0;
    c->store_bytes -= (double)n;
    return 1;
}

/* A checked file into the library: the job j becomes the write. 0, or -1 with
 * j->err. */
static int store_file(sbox *b, sb_client *c, sb_job *j, int cid, int admin, const char *owner)
{
    sb_file *old = sb_lib_find(b, j->kind, j->name);
    unsigned slot;
    memset(&j->old, 0, sizeof j->old);
    if (old != NULL && !admin && old->cid != cid) {
        sb_text t;
        sbt_init(&t);
        sbt_cat(&t, "Not stored: there is already a file of this name, by ", old->owner, ". Take another name.",
                (const char *)NULL);
        v2s_strcpy(j->err, sizeof j->err, t.s);
        return -1;
    }
    if (make_room(b, cid, admin, old, j->n, &slot, j->err, sizeof j->err) != 0)
        return -1;
    if (c != NULL && !store_allowance(b, c, j->n)) {
        v2s_strcpy(j->err, sizeof j->err, "Not stored: too much was stored in a short time. Try again in a minute.");
        return -1;
    }
    if (old != NULL)
        j->old = *old;
    j->f.used = 2;
    j->f.slot = (uint16_t)slot;
    j->f.kind = j->kind;
    v2s_strcpy(j->f.name, sizeof j->f.name, j->name);
    v2s_strcpy(j->f.owner, sizeof j->f.owner, owner);
    j->f.cid = cid;
    j->f.size = (uint32_t)j->n;
    j->f.changed = v2s_unix_ms(b->v) / 1000;
    b->files[slot] = j->f; /* taken, not there yet */
    j->what = J_WRITE;
    submit_write(b, j);
    return 0;
}

static void check_done(sbox *b, sb_job *j)
{
    sb_client *c = sb_client_find(b, j->client);
    if (c == NULL || b->stopping) { /* it left: nobody waits for it */
        sb_job_free(j);
        return;
    }
    if (j->rc == 0) {
        report(b, c, j);
        if (!sb_may_operate(b, c)) {
            v2s_strcpy(j->err, sizeof j->err, "This account may not store files here.");
            j->rc = -1;
        } else if (store_file(b, c, j, c->cid, c->max_rating >= SB_ADMIN, c->label) == 0) {
            return;
        }
    }
    c->storing = 0;
    b->st.uploads_refused++;
    up_line(b, c, j->id, V2_SBX_R_ERROR, j->err);
    sb_job_free(j);
}

static void write_done(sbox *b, sb_job *j)
{
    sb_client *c = sb_client_find(b, j->client);
    sb_file *f = &b->files[j->f.slot];
    sb_text t;
    if (j->rc != 0) {
        memset(f, 0, sizeof *f);
    } else {
        *f = j->f;
        f->used = 1;
        f->chg = ++b->seq;
        if (j->old.used && b->files[j->old.slot].used == 1 && same_file(&b->files[j->old.slot], &j->old))
            file_gone(b, &b->files[j->old.slot]);
        log_info("sweatbox: %s stored %s \"%s\" (%u bytes)", f->owner, sb_kind_name(f->kind), f->name,
                 (unsigned)f->size);
    }
    if (j->id != 0) {
        if (c != NULL)
            c->storing = 0;
        if (j->rc != 0) {
            b->st.uploads_refused++;
            up_line(b, c, j->id, V2_SBX_R_ERROR, j->err);
        } else {
            b->st.uploads++;
            sbt_init(&t);
            sbt_cat(&t, "Stored ", sb_kind_name(j->kind), " ", j->name, ".", (const char *)NULL);
            up_line(b, c, j->id, V2_SBX_R_OK, t.s);
        }
    } else if (j->client == 0) {
        sb_autosaved(b, j->ss, j->rc == 0, j->err);
    } else {
        if (j->rc == 0 && c != NULL) {
            sbt_init(&t);
            sbt_cat(&t, "Saved as ", j->name, ". Go on with it by: resume ", j->name, (const char *)NULL);
            sb_answer(b, c, t.s);
        }
        sb_job_over(b, j->client, j->rc != 0 ? j->err : NULL);
    }
}

static void put_away_text(const sb_sess *ss, sb_text *t)
{
    unsigned i;
    sbt_init(t);
    sbt_cat(t, "-\t", ss->name, "\t", ss->owner, "\t", (const char *)NULL);
    sbt_num(t, ss->owner_cid);
    sbt_cat(t, "\t", (const char *)NULL);
    sbt_num(t, ss->khz);
    sbt_cat(t, "\t", ss->airport, (const char *)NULL);
    for (i = 0; i < ss->nallowed; i++) {
        sbt_cat(t, "\t", (const char *)NULL);
        sbt_num(t, ss->allowed[i]);
    }
}

void sb_lib_put_away(sbox *b)
{
    sb_job *j;
    sb_sess *ss;
    if (b->nss == 0)
        return;
    if ((j = job_new(b, J_PUT_AWAY)) == NULL || (j->put = calloc(b->nss, sizeof *j->put)) == NULL) {
        sb_job_free(j);
        log_warn("sweatbox: no memory to keep the sessions");
        return;
    }
    for (ss = b->ss; ss; ss = ss->next) {
        struct sb_put *q = &j->put[j->nput];
        sb_text t;
        buf out;
        if (sbx_sim_airport(ss->sim) == NULL)
            continue; /* nothing in it yet */
        buf_init(&out, RUN_MAX);
        put_away_text(ss, &t);
        if (sbx_sim_save(ss->sim, &out) != 0 || out.err || !is_text(out.p, out.len) ||
            (q->head = malloc(t.n + 1u)) == NULL) {
            log_warn("sweatbox: session %u (%s) cannot be kept", (unsigned)ss->id, ss->name);
            buf_free(&out);
            continue;
        }
        memcpy(q->head, t.s, t.n + 1u);
        q->text = out.p;
        q->n = out.len;
        q->slot = ss->kept - 1;
        v2s_strcpy(q->name, sizeof q->name, ss->name);
        j->nput++;
    }
    submit_write(b, j);
}

static void put_away_done(sb_job *j)
{
    size_t i, n = 0;
    for (i = 0; i < j->nput; i++) {
        if (j->put[i].rc == 0)
            n++;
        else
            log_warn("sweatbox: the session %s cannot be kept: the database cannot be written, or has %u already",
                     j->put[i].name, RUN_SLOTS);
    }
    if (n > 0)
        log_info("sweatbox: %lu sessions are kept", (unsigned long)n);
}

/* Its session has ended for good. */
void sb_lib_forget(sbox *b, sb_sess *ss)
{
    sb_job *j;
    if (ss->kept == 0 || (j = job_new(b, J_FORGET)) == NULL)
        return;
    j->slot = (unsigned)ss->kept - 1u;
    ss->kept = 0;
    submit_write(b, j);
}

void sb_lib_bring_back(sbox *b)
{
    sb_job *j = job_new(b, J_BRING_BACK);
    if (j == NULL)
        return;
    j->on_n = ++b->on_n;
    j->max_sessions = b->v->cfg.sweatbox_sessions;
    submit_write(b, j); /* after one that puts away */
}

static void bring_back_done(sbox *b, sb_job *j)
{
    size_t i, n = 0;
    if (!b->on || b->stopping || j->on_n != b->on_n) /* off again: they stay where they are */
        return;
    if (j->rc != 0)
        log_warn("sweatbox: the sessions kept in the database cannot be read now");
    for (i = 0; i < j->nput; i++) {
        struct sb_put *q = &j->put[i];
        sb_sess *ss = q->made;
        q->made = NULL;
        if (ss != NULL) {
            char name[V2_SBX_FILENAME_MAX + 1];
            v2s_strcpy(name, sizeof name, ss->airport);
            sb_sess_airport(ss, name, sb_blob_take(q->apt, q->apt_n));
            q->apt = NULL;
            ss = sb_sess_open(b, NULL, NULL, ss, q->err, sizeof q->err);
        }
        if (ss == NULL) {
            char key[64];
            run_key(key, sizeof key, j->edge, (unsigned)q->slot);
            log_warn("sweatbox: a kept session stays in the database (setting %s) and is not running: %s", key, q->err);
            continue;
        }
        ss->was[0] = ss->owner_cid;
        ss->more = 1; /* its aircraft go on the network over the next ticks */
        ss->kept = q->slot + 1;
        n++;
    }
    if (n > 0)
        log_info("sweatbox: %lu sessions are back, paused", (unsigned long)n);
}

static void job_done(v2s_job *vj)
{
    sb_job *j = (sb_job *)vj;
    sbox *b = vj->v->sbx;
    sb_client *c;
    if (b == NULL) {
        sb_job_free(j);
        return;
    }
    switch (j->what) {
    case J_INDEX: index_done(b, j); break;
    case J_CHECK:
        next_of(b, &b->reads);
        check_done(b, j);
        return;
    case J_READ:
        if (j->why != SB_FOR_GET) {
            next_of(b, &b->reads);
            sb_load_done(b, j); /* takes it over */
            return;
        }
        if ((c = sb_client_find(b, j->client)) != NULL) {
            c->gets--;
            if (j->rc != 0) {
                up_line(b, c, j->id, V2_SBX_R_ERROR, j->err);
            } else {
                sb_blob *blob = sb_blob_take(j->text, j->n);
                j->text = NULL;
                if (blob != NULL)
                    sb_send_file(b, c, j->id, j->kind, j->name, blob);
            }
        }
        break;
    case J_WRITE:
        write_done(b, j);
        next_write(b);
        break;
    case J_REMOVE:
        if (b->files[j->old.slot].used == 2)
            memset(&b->files[j->old.slot], 0, sizeof b->files[0]);
        if ((c = sb_client_find(b, j->client)) != NULL)
            sb_answer(b, c, "Deleted.");
        sb_job_over(b, j->client, NULL);
        next_write(b);
        break;
    case J_CONFIG:
        if (j->rc == 0)
            sb_config_done(b, sb_client_find(b, j->client), j->key, j->value);
        sb_job_over(b, j->client, j->rc != 0 ? j->err : NULL);
        break;
    case J_PUT_AWAY:
        put_away_done(j);
        next_write(b);
        break;
    case J_BRING_BACK:
        next_write(b);
        bring_back_done(b, j);
        break;
    case J_FORGET:
        if (j->rc != 0)
            log_warn("sweatbox: a session that was closed is still in the database, and will be back");
        next_write(b);
        break;
    default: break;
    }
    sb_job_free(j);
}

/* ---- on the loop: what is asked for ------------------------------------------------------------- */

static void no_file(char *err, size_t cap, int kind, const char *name)
{
    sb_text t;
    sbt_init(&t);
    sbt_cat(&t, "There is no ", sb_kind_name(kind), " ", name, " on this server. See: files", (const char *)NULL);
    v2s_strcpy(err, cap, t.s);
}

int sb_lib_read(sbox *b, sb_client *c, int why, uint32_t id, int kind, const char *name, char *err, size_t cap)
{
    const sb_file *f = sb_lib_find(b, kind, name);
    sb_job *j;
    if (f == NULL && kind == V2_SBX_F_AIRPORT) { /* EIDW may be the airport and not the file's name */
        size_t i;
        for (i = 0; i < SB_SLOTS && f == NULL; i++)
            if (b->files[i].used == 1 && b->files[i].kind == kind && b->files[i].icao[0] &&
                sb_same(b->files[i].icao, name))
                f = &b->files[i];
    }
    if (f == NULL) {
        no_file(err, cap, kind, name);
        return -1;
    }
    if ((j = job_new(b, J_READ)) == NULL) {
        v2s_strcpy(err, cap, "The server is out of memory.");
        return -1;
    }
    j->client = c->id;
    j->why = (uint8_t)why;
    j->id = id;
    j->ss = c->cur;
    j->kind = (uint8_t)kind;
    j->f = *f;
    v2s_strcpy(j->name, sizeof j->name, f->name);
    if (why == SB_FOR_GET)
        submit(b, j);
    else
        submit_to(b, &b->reads, j);
    return 0;
}

int sb_lib_read_airport(sbox *b, sb_job *j, const char *name, char *err, size_t cap)
{
    const sb_file *f = sb_lib_find(b, V2_SBX_F_AIRPORT, name);
    size_t i;
    for (i = 0; i < SB_SLOTS && f == NULL; i++)
        if (b->files[i].used == 1 && b->files[i].kind == V2_SBX_F_AIRPORT && b->files[i].icao[0] &&
            sb_same(b->files[i].icao, name))
            f = &b->files[i];
    if (f == NULL) {
        no_file(err, cap, V2_SBX_F_AIRPORT, name);
        return -1;
    }
    j->old = *f;
    v2s_strcpy(j->apt_name, sizeof j->apt_name, f->name);
    submit_to(b, &b->reads, j);
    return 0;
}

void sb_lib_upload(sbox *b, sb_client *c, uint32_t id, int kind, const char *name, char *p, size_t n)
{
    sb_job *j = job_new(b, J_CHECK);
    size_t i;
    if (j == NULL) {
        free(p);
        c->storing = 0;
        up_line(b, c, id, V2_SBX_R_ERROR, "The server is out of memory.");
        return;
    }
    j->client = c->id;
    j->id = id;
    j->kind = (uint8_t)kind;
    v2s_strcpy(j->name, sizeof j->name, name);
    j->text = p;
    j->n = n;
    /* The airport an .air seems to be for: its name begins with a letter code
     * that the library has ("KBOS morning"), or it is that of the session. */
    if (kind == V2_SBX_F_SCENARIO) {
        const sb_sess *ss = sb_sess_find(b, c->cur);
        const sb_file *f = NULL;
        size_t k = strcspn(name, " _-.");
        for (i = 0; i < SB_SLOTS && f == NULL; i++)
            if (b->files[i].used == 1 && b->files[i].kind == V2_SBX_F_AIRPORT && k > 2 &&
                sb_same_n(name, b->files[i].icao, k))
                f = &b->files[i];
        if (f == NULL && ss != NULL && ss->airport[0])
            f = sb_lib_find(b, V2_SBX_F_AIRPORT, ss->airport);
        if (f != NULL)
            j->old = *f;
    }
    submit_to(b, &b->reads, j);
}

int sb_lib_save(sbox *b, sb_client *c, const char *name, const sb_sess *ss, char *p, size_t n, char *err, size_t cap)
{
    const sbx_apt *a = sbx_sim_airport(ss->sim);
    sb_job *j = job_new(b, J_WRITE);
    if (j == NULL || !is_text(p, n)) {
        free(p);
        sb_job_free(j);
        v2s_strcpy(err, cap, "The session cannot be written.");
        return -1;
    }
    j->client = c != NULL ? c->id : 0;
    j->ss = ss->id;
    j->kind = V2_SBX_F_SAVED;
    j->text = p;
    j->n = n;
    v2s_strcpy(j->name, sizeof j->name, name);
    if (a != NULL)
        v2s_strcpy(j->f.icao, sizeof j->f.icao, a->icao);
    j->f.aircraft = (uint32_t)sbx_sim_count(ss->sim);
    if (store_file(b, c, j, c != NULL ? c->cid : ss->owner_cid, c != NULL && c->max_rating >= SB_ADMIN,
                   c != NULL ? c->label : ss->owner) != 0) {
        v2s_strcpy(err, cap, j->err);
        sb_job_free(j);
        return -1;
    }
    return 0;
}

#define AUTOSAVES 9 /* of sessions with the same name */

/* "NAME autosave", "NAME autosave 2"...: the first that no file has, also none
 * on its way; if all are taken, the owner's own oldest. -1: they are all others'. */
static int autosave_name(const sbox *b, const sb_sess *ss, char out[V2_SBX_FILENAME_MAX + 1])
{
    char base[sizeof ss->name], name[V2_SBX_FILENAME_MAX + 1];
    int64_t oldest = 0;
    size_t i, n = 0;
    unsigned k;
    int found = -1;
    for (i = 0; ss->name[i] != '\0' && n < sizeof base - 1u; i++) { /* a session's name may have any letters */
        char c = v2_sbx_filename_ok(slice_make(ss->name + i, 1)) || (n > 0 && (ss->name[i] == ' ' || ss->name[i] == '.'))
                     ? ss->name[i] : '_';
        if (n > 0 || c != '_')
            base[n++] = c;
    }
    base[n] = '\0';
    for (k = 1; k <= AUTOSAVES; k++) {
        const sb_file *f = NULL;
        v2s_strcpy(name, sizeof name, n > 0 ? base : "Session");
        v2s_strcpy(name + strlen(name), sizeof name - strlen(name), " autosave");
        if (k > 1) {
            size_t e = strlen(name);
            name[e] = ' ';
            name[e + 1u] = (char)('0' + k);
            name[e + 2u] = '\0';
        }
        for (i = 0; i < SB_SLOTS && f == NULL; i++)
            if (b->files[i].used && b->files[i].kind == V2_SBX_F_SAVED && sb_same(b->files[i].name, name))
                f = &b->files[i];
        if (f == NULL || (f->used == 1 && f->cid == ss->owner_cid && (found != 0 || f->changed < oldest))) {
            memcpy(out, name, sizeof name);
            found = 0;
            if (f == NULL)
                return 0;
            oldest = f->changed;
        }
    }
    return found;
}

int sb_lib_autosave(sbox *b, sb_sess *ss, char *err, size_t cap)
{
    char name[V2_SBX_FILENAME_MAX + 1];
    buf out;
    if (autosave_name(b, ss, name) != 0) {
        v2s_strcpy(err, cap, "Files of others have all the names it could take.");
        return -1;
    }
    buf_init(&out, V2_SBX_FILE_MAX);
    if (sbx_sim_save(ss->sim, &out) != 0 || out.err) {
        buf_free(&out);
        v2s_strcpy(err, cap, "It is too large for a file.");
        return -1;
    }
    return sb_lib_save(b, NULL, name, ss, out.p, out.len, err, cap);
}

int sb_lib_remove(sbox *b, sb_client *c, sb_file *f, char *err, size_t cap)
{
    sb_job *j = job_new(b, J_REMOVE);
    uint16_t slot = f->slot;
    if (j == NULL) {
        v2s_strcpy(err, cap, "The server is out of memory.");
        return -1;
    }
    j->client = c->id;
    j->old = *f;
    log_info("sweatbox: %s deleted %s \"%s\"", c->label, sb_kind_name(f->kind), f->name);
    file_gone(b, f);
    b->files[slot].used = 2; /* until its rows are empty */
    b->files[slot].slot = slot;
    submit_write(b, j);
    return 0;
}

void sb_lib_config(sbox *b, sb_client *c, const char *key, const char *value)
{
    sb_job *j = job_new(b, J_CONFIG);
    if (j == NULL) {
        sb_job_over(b, c->id, "The server is out of memory.");
        return;
    }
    j->client = c->id;
    v2s_strcpy(j->key, sizeof j->key, key);
    v2s_strcpy(j->value, sizeof j->value, value);
    submit(b, j);
}

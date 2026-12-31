/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox (sweatbox.h): its files in the store's settings table, all of it
 * on worker threads.
 *
 *   sweatbox.enabled, sweatbox.min_rating   what an administrator set
 *   sweatbox.file.SLOT          about one file: fields between tabs; "" free
 *   sweatbox.data.SLOT.PART     its bytes, at most SB_CHUNK each; navigation data as base64
 *   sweatbox.run.EDGE.N         a session put away at a stop
 *   sweatbox.rund.EDGE.N.PART   its bytes, or
 *   sweatbox.rune.EDGE.N.PART   there: the row says where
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
 * While a file is written, and while one is deleted, the row about it says
 * "0 EDGE": no file for anybody, and the server EDGE is not done with the parts.
 * One that stops or breaks down then finds that row when it is back, empties
 * the parts and frees the slot. At a stop a worker leaves a file that is not whole
 * yet: the running sessions have to get into the store, and there is little time.
 *
 * Navigation data is a file like the others, but not text: a store keeps only
 * that, so it is in there as base64, and counts as such in all limits. Its slots
 * are behind those of the other files (SB_NAV_SLOTS): a server of the group from
 * before there was navigation data takes a row it cannot read for a free one.
 * Everybody who may use the sweatbox has all of it, whoever stored it.
 * That of the whole world is there once, in slots of its own (SB_WORLD_SLOTS), and
 * counts for no account: whoever stores another one puts it in the place of the one
 * before. The clients of openfsd make nothing else of the user's files. What has the
 * surroundings of one airport is from older ones, and is used as long as it is the latest.
 *
 * A session put away stays in its row when it is brought back: a crash finds it
 * there. The row goes when its session is put away again (the new bytes are
 * written beside the old ones, then the one row that says where they are),
 * when the session is saved in the library because nobody was there any more,
 * and when somebody closes it. What cannot be read, or has no room now, stays
 * where it is. */
#include "v2srv/sweatbox.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "crypto/crypto.h"
#include "text/server.h"

#define FILE_KEY "sweatbox.file."
#define DATA_KEY "sweatbox.data."
#define RUN_KEY "sweatbox.run."
#define RUND_KEY "sweatbox.rund."
#define RUNE_KEY "sweatbox.rune."
#define ENABLED_KEY "sweatbox.enabled"
#define RATING_KEY "sweatbox.min_rating"
#define HOME_FLIGHTS 500u /* of a scenario that are looked at to find its airport */
#define MAX_FILES_SHARE 4u   /* of the slots, one account has a quarter at most */
#define RUN_MAX (4u * 1024u * 1024u) /* a session put away */
#define RUN_SLOTS 100u /* rows for them: more than can run, for those that cannot be brought back */
#define INDEX_AGAIN_US 3000000u

#define SB_META_MAX 400u     /* the row about a file */
#define UNFINISHED 3         /* sb_file.used in an index: the parts of something are there that this server did not finish */
enum { J_INDEX = 1, J_READ, J_CHECK, J_WRITE, J_REMOVE, J_CONFIG, J_PUT_AWAY, J_BRING_BACK, J_FORGET, J_CLEAN };

void sb_job_free(sb_job *j)
{
    size_t i;
    if (j == NULL)
        return;
    free(j->text);
    free(j->nav_text);
    sb_apt_got_free(j->got, j->ngot);
    sb_apt_got_free(j->has, j->nhas);
    sb_index_drop(j->index);
    sbx_nav_drop(j->nav);
    sb_navset_drop(j->navset);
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
        sb_apt_got_free(j->put[i].has, j->put[i].nhas);
        sb_sess_free(j->put[i].made);
    }
    free(j->put);
    sb_moved_free(j->moved, j->nmoved);
    free(j);
}

/* For c, or (NULL) for the server itself: then what goes wrong is for the log. */
static text_lang lang_of(const sb_client *c) { return c != NULL ? c->lang : TEXT_ENGLISH; }

static sb_job *job_new(const sbox *b, uint8_t what, const sb_client *c)
{
    sb_job *j = calloc(1, sizeof *j);
    if (j == NULL)
        return NULL;
    j->what = what;
    j->lang = lang_of(c);
    j->edge = b->v->cfg.edge_id;
    j->seed = (uint64_t)v2s_unix_ms(b->v) + b->next_id;
    j->max_aircraft = b->v->cfg.sweatbox_aircraft;
    j->on = j->min_rating = -1;
    j->quit = &b->quit;
    sbx_issues_init(&j->issues);
    j->issues.lang = j->lang;
    return j;
}

/* Why the job failed. */
static void fail(sb_job *j, const char *fmt, ...) TEXT_PRINTF(2, 3);
static void fail(sb_job *j, const char *fmt, ...)
{
    sb_text t;
    va_list ap;
    sbt_init(&t);
    va_start(ap, fmt);
    sbt_vput(&t, fmt, ap);
    va_end(ap);
    sb_cut(j->err, sizeof j->err, slice_cstr(t.s));
    j->rc = -1;
}

/* ---- names ------------------------------------------------------------------------ */

int sb_kind_of(const char *w, size_t n)
{
    if (sb_same_n(w, "airport", n) || sb_same_n(w, "airports", n))
        return V2_SBX_F_AIRPORT;
    if (sb_same_n(w, "scenario", n) || sb_same_n(w, "scenarios", n))
        return V2_SBX_F_SCENARIO;
    if (sb_same_n(w, "saved", n))
        return V2_SBX_F_SAVED;
    if (sb_same_n(w, "navdata", n))
        return V2_SBX_F_NAVDATA;
    return 0;
}

int sb_lib_name(slice s, char out[V2_SBX_FILENAME_MAX + 1])
{
    static const char *const ext[] = {SBX_AIRPORT_EXT, SBX_SCENARIO_EXT, SBX_NAV_EXT, ".apt", ".air", ".json"};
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

static int is_nav(const sb_file *f) { return f->used == 1 && f->kind == V2_SBX_F_NAVDATA; }
static int is_world(const sb_file *f) { return f->kind == V2_SBX_F_NAVDATA && f->icao[0] == '\0'; }

sb_file *sb_lib_find(sbox *b, int kind, const char *name, int cid)
{
    sb_file *others = NULL;
    size_t i;
    for (i = 0; i < SB_ALL_SLOTS; i++) {
        sb_file *f = &b->files[i];
        if (f->used != 1 || f->kind != kind || !sb_same(f->name, name))
            continue;
        if (f->cid == cid)
            return f;
        if (others == NULL)
            others = f;
    }
    return others;
}

/* Is a file of that name, which only one of this kind can have, somebody else's? */
static const sb_file *taken(const sbox *b, int kind, const char *name, int cid)
{
    size_t i;
    for (i = 0; i < SB_ALL_SLOTS && kind != V2_SBX_F_NAVDATA; i++)
        if (b->files[i].used == 1 && b->files[i].kind == kind && b->files[i].cid != cid && sb_same(b->files[i].name, name))
            return &b->files[i];
    return NULL;
}

sb_file *sb_lib_find_of(sbox *b, const char *name, int owner)
{
    size_t i;
    for (i = 0; i < SB_ALL_SLOTS; i++)
        if (is_nav(&b->files[i]) && b->files[i].cid == owner && sb_same(b->files[i].name, name))
            return &b->files[i];
    return NULL;
}

void sb_nav_ref(const char *name, int cid, char out[64])
{
    sb_text t;
    sbt_init(&t);
    sbt_cat(&t, name, "@", (const char *)NULL); /* no file's name has one */
    sbt_num(&t, cid);
    v2s_strcpy(out, 64, t.s);
}

void sb_nav_called(const char *ref, char out[V2_SBX_FILENAME_MAX + 1])
{
    size_t n = strcspn(ref, "@");
    n = n > V2_SBX_FILENAME_MAX ? V2_SBX_FILENAME_MAX : n;
    memcpy(out, ref, n);
    out[n] = '\0';
}

const sb_file *sb_nav_ref_file(sbox *b, const char *ref, const char *icao)
{
    char name[V2_SBX_FILENAME_MAX + 1];
    const char *at = strchr(ref, '@');
    const sb_file *f = NULL;
    int cid;
    if (at != NULL && slice_to_int(slice_make(at + 1, strcspn(at + 1, "?")), 1, 0x7fffffff, &cid) == 0) {
        sb_nav_called(ref, name);
        f = sb_lib_find_of(b, name, cid);
    }
    return f != NULL ? f : sb_lib_nav_for(b, icao);
}

/* Which of two files with navigation data has the later cycle: > 0 the first, 0 it is the same. */
static int later(const sb_file *a, const sb_file *b)
{
    return a->from[0] != '\0' && b->from[0] != '\0' ? strcmp(a->from, b->from) : strcmp(a->cycle, b->cycle);
}

static int better(const sb_file *a, const sb_file *b)
{
    int k = later(a, b);
    return k != 0 ? k > 0 : is_world(a) != is_world(b) ? is_world(a) : a->changed > b->changed;
}

/* whole: that of the whole world, too. */
static const sb_file *nav_of(const sbox *b, const char *icao, int whole)
{
    const sb_file *best = NULL;
    size_t i;
    for (i = 0; i < SB_ALL_SLOTS; i++) {
        const sb_file *f = &b->files[i];
        if (is_nav(f) && (is_world(f) ? whole : sb_same(f->icao, icao)) && (best == NULL || better(f, best)))
            best = f;
    }
    return best;
}

const sb_file *sb_lib_nav_for(const sbox *b, const char *icao) { return nav_of(b, icao, 1); }

/* The navigation data of the whole world, of which there is one. */
static sb_file *world_file(sbox *b)
{
    size_t i;
    for (i = 0; i < SB_ALL_SLOTS; i++)
        if (is_nav(&b->files[i]) && is_world(&b->files[i]))
            return &b->files[i];
    return NULL;
}

int sb_nav_over(const sbox *b, const char *to)
{
    int64_t z = v2s_unix_ms(b->v) / 86400000 + 719468, era = z / 146097, day = z - era * 146097;
    int64_t yoe = (day - day / 1460 + day / 36524 - day / 146096) / 365, doy = day - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153, m = mp < 10 ? mp + 3 : mp - 9, y = yoe + era * 400 + (m <= 2);
    int64_t last = 0;
    size_t i;
    for (i = 0; i < 10; i++) { /* "2026-02-18" */
        if (i == 4 || i == 7 ? to[i] != '-' : !(to[i] >= '0' && to[i] <= '9'))
            return 0;
        if (i != 4 && i != 7)
            last = last * 10 + (to[i] - '0');
    }
    return to[10] == '\0' && last < (y * 100 + m) * 100 + doy - (153 * mp + 2) / 5 + 1;
}

/* What a file takes in the store. */
static size_t stored_size(int kind, size_t n) { return kind == V2_SBX_F_NAVDATA ? base64_encoded_len(n, 0) : n; }

int sb_lib_mine(const sb_client *c, const sb_file *f)
{
    return c->max_rating >= SB_ADMIN || (f->cid > 0 && f->cid == c->cid);
}

size_t sb_lib_count(const sbox *b, size_t *bytes)
{
    size_t i, n = 0;
    *bytes = 0;
    for (i = 0; i < SB_ALL_SLOTS; i++)
        if (b->files[i].used == 1) {
            n++;
            *bytes += stored_size(b->files[i].kind, b->files[i].size);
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
    size_t parts, all;       /* rows there; with the empty ones */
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
 * text for every store. *parts: how many. quit: -1 also when that is set. NULL: none. */
static int rows_write(store *db, const char *prefix, const char *p, size_t n, size_t *parts, const a32 *quit)
{
    char key[64], val[SB_CHUNK + 1];
    *parts = 0;
    while (n > 0) {
        size_t k = n < SB_CHUNK ? n : SB_CHUNK;
        if (k < n)
            while (k > 0 && ((unsigned char)p[k] & 0xC0u) == 0x80u)
                k--;
        if (k == 0 || *parts >= 10000u || (quit != NULL && a32_load(quit) != 0))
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

static int rows_clear(store *db, const char *prefix, size_t from, size_t to, const a32 *quit)
{
    char key[64];
    int rc = 0;
    for (; from < to; from++) {
        if (quit != NULL && a32_load(quit) != 0)
            return -1;
        v2s_strcpy(key, sizeof key, prefix);
        key_num(key, sizeof key, from, 4);
        if (store_config_set(db, key, "") != 0)
            rc = -1;
    }
    return rc;
}

/* Their number, up to the last one with something in it. */
static void count_full(void *ctx, const char *key, const char *value)
{
    rows *r = ctx;
    (void)key;
    r->all++;
    if (*value != '\0')
        r->parts = r->all;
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

/* About a file: "1 kind name icao cid owner size aircraft changed parts digest", and of navigation data "cycle from to 1 source",
 * too. (That 1 says that it is for everybody. Older servers had others with 0, for the one who stored them, and saved sessions
 * with the number of an account at the end: those are for everybody now.) */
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
    if (f->kind == V2_SBX_F_NAVDATA)
        sbt_cat(&t, "\t", f->cycle, "\t", f->from, "\t", f->to, "\t1\t", f->source, (const char *)NULL);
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
    if (!slice_eq_cstr(next_field(&r), "1") || slice_to_int(next_field(&r), V2_SBX_F_AIRPORT, V2_SBX_F_NAVDATA, &kind) != 0)
        return -1;
    name = next_field(&r);
    if (!v2_sbx_filename_ok(name) || copy_field(f->name, sizeof f->name, name) != 0 ||
        copy_field(f->icao, sizeof f->icao, next_field(&r)) != 0 ||
        slice_to_int(next_field(&r), 0, 0x7fffffff, &cid) != 0 ||
        copy_field(f->owner, sizeof f->owner, next_field(&r)) != 0 ||
        slice_to_int(next_field(&r), 1, (int)v2_sbx_file_max(kind), &size) != 0 ||
        slice_to_int(next_field(&r), 0, 100000, &aircraft) != 0) /* the file's, not the session's */
        return -1;
    {
        int64_t t;
        if (slice_to_i64(next_field(&r), &t) != 0)
            return -1;
        f->changed = t;
    }
    if (slice_to_int(next_field(&r), 1, 10000, &chunks) != 0 || copy_field(f->digest, sizeof f->digest, next_field(&r)) != 0)
        return -1;
    if (kind != V2_SBX_F_NAVDATA)
        r.n = 0;
    if (copy_field(f->cycle, sizeof f->cycle, next_field(&r)) != 0 ||
        copy_field(f->from, sizeof f->from, next_field(&r)) != 0 || copy_field(f->to, sizeof f->to, next_field(&r)) != 0)
        return -1;
    (void)next_field(&r);
    if (copy_field(f->source, sizeof f->source, next_field(&r)) != 0)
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

/* "0 EDGE": this server is at work in the slot. */
static void unfinished(char *row, size_t cap, unsigned edge)
{
    v2s_strcpy(row, cap, "0\t");
    key_num(row, cap, edge, 5);
}

/* The parts of a file, and then the row about it. If it does not get that far, the row says that there is something to do. */
static void slot_empty(store *db, const sb_file *f, unsigned edge, const a32 *quit)
{
    char row[64], data[64], mark[16];
    slot_key(row, sizeof row, f->slot);
    data_prefix(data, sizeof data, DATA_KEY, f->slot, 0, 0);
    unfinished(mark, sizeof mark, edge);
    if (store_config_set(db, row, mark) == 0 && rows_clear(db, data, 0, f->chunks, quit) == 0)
        (void)store_config_set(db, row, "");
}

int sb_lib_file_read(store *db, const sb_file *f, char **p, size_t *n, text_lang lang, char *err, size_t cap)
{
    char key[64], digest[17];
    data_prefix(key, sizeof key, DATA_KEY, f->slot, 0, 0);
    if (rows_read(db, key, stored_size(f->kind, v2_sbx_file_max(f->kind)) + 1u, p, n) != 0) {
        v2s_strcpy(err, cap, TL(lang, server_sweatbox_file_store_down));
        return -1;
    }
    if (f->kind == V2_SBX_F_NAVDATA) { /* in its place: never longer than what is read already */
        size_t k = base64_decode(slice_make(*p, *n), (unsigned char *)*p, *n);
        *n = k != (size_t)-1 ? k : 0;
    }
    digest_of(*p, *n, digest);
    if (*n != f->size || strcmp(digest, f->digest) != 0) {
        free(*p);
        *p = NULL;
        v2s_strcpy(err, cap, TL(lang, server_sweatbox_file_damaged));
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
    char mark[16];
    if (*value == '\0' || slice_to_int(slice_cstr(key + n), 0, (int)SB_ALL_SLOTS - 1, &slot) != 0)
        return;
    if (meta_read(value, &f) != 0) {
        unfinished(mark, sizeof mark, j->edge);
        if (strcmp(value, mark) != 0)
            return;
        memset(&f, 0, sizeof f);
        f.used = UNFINISHED;
    }
    f.slot = (uint16_t)slot;
    j->files[slot] = f;
}

static void run_index(sb_job *j, store *db)
{
    char v[32];
    int rc, x;
    j->files = calloc(SB_ALL_SLOTS, sizeof *j->files);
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

static void put_issue(sb_text *t, text_lang lang, const sbx_issue *x)
{
    sbt_init(t);
    if (x->line > 0)
        sbt_put(t, TL(lang, server_sweatbox_file_line), x->line, x->text);
    else
        sbt_cat(t, x->text, (const char *)NULL);
}

static void first_issue(sb_job *j, const char *otherwise)
{
    size_t i;
    sb_text t;
    for (i = 0; i < j->issues.n && j->issues.v[i].severity != SBX_ERROR; i++) {
    }
    if (i < j->issues.n) {
        put_issue(&t, j->lang, &j->issues.v[i]);
        otherwise = t.s;
    }
    fail(j, "%s", otherwise);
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

/* An airport that travels in a scenario, made ready here: a made-up one within the size limit takes a second. */
static void carried(sb_job *j, const sbx_apt *a, sb_got *g)
{
    char *p, err[SB_WHY_MAX] = "";
    size_t n;
    g->from = V2_SBX_FROM_FILE;
    v2s_strcpy(g->icao, sizeof g->icao, a->icao);
    apt_file(a, &p, &n);
    if (p != NULL) {
        digest_of(p, n, g->digest);
        g->made = sbx_field_make(slice_make(p, n), j->lang, err, sizeof err);
    }
    if (g->made == NULL) {
        g->why = SB_NOT_BECAUSE;
        sb_cut(g->err, sizeof g->err, slice_cstr(err[0] ? err : TL(j->lang, server_sweatbox_airport_unusable_its)));
    }
    free(p);
}

/* What a scenario needs: its own airports are here already, the others are to be looked for. */
static void scenario_airports(sb_job *j)
{
    char name[SBX_SIM_FIELDS][SBX_NAME_MAX + 1];
    const sbx_air *air = &j->air;
    size_t n = sbx_air_airports(air, name), i, k;
    if ((j->got = calloc(SBX_SIM_FIELDS + 1u, sizeof *j->got)) == NULL) {
        fail(j, "%s", TL(j->lang, server_sweatbox_out_of_memory));
        return;
    }
    if (air->own_airport != NULL)
        carried(j, air->own_airport, &j->got[j->ngot++]);
    for (i = 0; i < n; i++) {
        sb_got *g = &j->got[j->ngot];
        if (air->own_airport != NULL && ((i == 0 && air->airport[0] != '\0') || sb_same(name[i], air->own_airport->icao)))
            continue;
        for (k = 0; k < air->nmore && !(air->more[k].layout != NULL && sb_same(air->more[k].icao, name[i])); k++) {
        }
        if (k < air->nmore) {
            carried(j, air->more[k].layout, g);
        } else {
            g->wanted = 1;
            sb_cut(g->file.name, sizeof g->file.name, slice_cstr(name[i]));
        }
        j->ngot++;
    }
}

/* ---- saved sessions ---- */

typedef struct {             /* on a worker: where the layouts of a session that is read come from */
    store *db;
    sb_job *j;               /* NULL: the server's airport data cannot be asked */
    text_lang lang;
    sb_got *has;
    size_t n;
} layouts;

typedef struct {
    const char *digest;
    sb_file f;
} by_digest;

static void on_digest(void *ctx, const char *key, const char *value)
{
    by_digest *q = ctx;
    int slot;
    sb_file f;
    if (*value == '\0' || q->f.used || slice_to_int(slice_cstr(key + strlen(FILE_KEY)), 0, (int)SB_SLOTS - 1, &slot) != 0 ||
        meta_read(value, &f) != 0 || f.kind != V2_SBX_F_AIRPORT || strcmp(f.digest, q->digest) != 0)
        return;
    q->f = f;
    q->f.slot = (uint16_t)slot;
}

/* sbx_layout_fn: "library DIGEST", or "source DIGEST ID": that one only the loop can get, and then the session is read again. */
static sbx_field *layout_named(void *ctx, const char *icao, const char *name)
{
    layouts *l = ctx;
    slice r = slice_cstr(name), what = slice_make(name, strcspn(name, " ")), digest;
    char err[SB_WHY_MAX], d[17];
    sbx_field *made = NULL;
    sb_got *g;
    size_t i;
    r = slice_drop(r, what.n + (what.n < r.n ? 1u : 0u));
    digest = slice_make(r.p, r.n < 16u ? r.n : 16u);
    r = slice_drop(r, digest.n + (digest.n < r.n ? 1u : 0u));
    if (digest.n != 16 || l->n == SBX_SIM_FIELDS)
        return NULL;
    memcpy(d, digest.p, 16);
    d[16] = '\0';
    g = &l->has[l->n];
    memset(g, 0, sizeof *g);
    v2s_strcpy(g->icao, sizeof g->icao, icao);
    memcpy(g->digest, d, sizeof g->digest);
    if (slice_eq_cstr(what, "library")) {
        by_digest q;
        char *p = NULL;
        size_t n;
        memset(&q, 0, sizeof q);
        q.digest = d;
        if (store_config_prefix(l->db, FILE_KEY, on_digest, &q) != 0 || !q.f.used ||
            sb_lib_file_read(l->db, &q.f, &p, &n, l->lang, err, sizeof err) != 0)
            return NULL;
        g->from = V2_SBX_FROM_LIBRARY;
        g->file = q.f;
        made = sbx_field_make(slice_make(p, n), l->lang, err, sizeof err);
        free(p);
    } else if (slice_eq_cstr(what, "source") && l->j != NULL) {
        sb_job *j = l->j;
        for (i = 0; i < j->ngot && strcmp(j->got[i].digest, d) != 0; i++) {
        }
        if (i < j->ngot) { /* the second time: a layout of its own, from the same bytes. Its count is not for this thread */
            if (j->got[i].f == NULL || strcmp(j->got[i].f->digest, d) != 0)
                return NULL;
            g->from = V2_SBX_FROM_SERVER;
            (void)copy_field(g->entry, sizeof g->entry, r);
            made = sbx_field_make(slice_make(j->got[i].f->file->p, j->got[i].f->file->n), TEXT_ENGLISH, err, sizeof err);
        } else if (j->got_all == 0 && j->ngot < SBX_SIM_FIELDS &&
                   (j->got != NULL || (j->got = calloc(SBX_SIM_FIELDS + 1u, sizeof *j->got)) != NULL)) {
            sb_got *q = &j->got[j->ngot++];
            v2s_strcpy(q->icao, sizeof q->icao, icao);
            memcpy(q->digest, d, sizeof q->digest);
            q->from = V2_SBX_FROM_SERVER;
            q->wanted = 1;
            j->again = 1;
        }
    }
    if (made != NULL)
        l->n++;
    return made;
}

/* A session from its text, with a list of its airports, *has. 0, or -1 with err (or ""). */
static int sess_load(sb_sess *ss, slice text, store *db, sb_job *j, text_lang lang, sb_got **has, size_t *nhas, char *err, size_t cap)
{
    sbx_sim_place at[SBX_SIM_FIELDS];
    layouts l;
    size_t n, i, k;
    memset(&l, 0, sizeof l);
    l.db = db;
    l.j = j;
    l.lang = lang;
    if ((l.has = calloc(SBX_SIM_FIELDS + 1u, sizeof *l.has)) == NULL)
        return -1;
    if (sbx_sim_load_with(ss->sim, text, layout_named, &l, err, cap) != 0) {
        free(l.has);
        return -1;
    }
    n = sbx_sim_places(ss->sim, at);
    for (i = 0; i < n; i++) {
        sb_got *g;
        for (k = 0; k < l.n && !sb_same(l.has[k].icao, at[i].icao); k++) {
        }
        if (k < l.n || l.n == SBX_SIM_FIELDS)
            continue;
        g = &l.has[l.n++]; /* it was in the text */
        v2s_strcpy(g->icao, sizeof g->icao, at[i].icao);
        g->from = V2_SBX_FROM_FILE;
        digest_of(sbx_field_file(at[i].f).p, sbx_field_file(at[i].f).n, g->digest);
    }
    *has = l.has;
    *nhas = l.n;
    return 0;
}

/* Navigation data for a session: j->nav, or why not in j->nav_err. */
static void run_nav(sb_job *j, store *db)
{
    if (j->navset != NULL) /* a session has it */
        return;
    if (sb_lib_file_read(db, &j->nav_f, &j->nav_text, &j->nav_n, j->lang, j->nav_err, sizeof j->nav_err) != 0)
        return;
    if (sbx_nav_read(slice_make(j->nav_text, j->nav_n), &j->nav, j->lang, j->nav_err, sizeof j->nav_err) != 0)
        j->nav = NULL;
    else
        sbx_nav_get_about(j->nav, &j->about);
}

static void run_read(sb_job *j, store *db)
{
    if (j->nav_step == 1) {
        run_nav(j, db);
        return;
    }
    if (j->text == NULL && sb_lib_file_read(db, &j->f, &j->text, &j->n, j->lang, j->err, sizeof j->err) != 0) {
        j->rc = -1;
        return;
    }
    if (j->why == SB_FOR_SCENARIO) {
        parse(j);
        if (j->rc != 0)
            first_issue(j, TL(j->lang, server_sweatbox_file_unreadable));
        else
            scenario_airports(j);
    } else if (j->why == SB_FOR_RESUME) {
        j->again = 0;
        j->made = sb_sess_make(j->seed, j->max_aircraft, j->lang);
        if (j->made == NULL ||
            sess_load(j->made, slice_make(j->text, j->n), db, j, j->lang, &j->has, &j->nhas, j->err, sizeof j->err) != 0) {
            if (j->err[0] == '\0')
                fail(j, "%s", TL(j->lang, server_sweatbox_file_resume_unreadable));
            j->rc = -1;
        } else if (j->again) { /* the loop gets what is missing */
            sb_sess_free(j->made);
            j->made = NULL;
            sb_apt_got_free(j->has, j->nhas);
            j->has = NULL;
            j->nhas = 0;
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

/* The bytes to store in place of those that came. */
static void take_out(sb_job *j, buf *out)
{
    free(j->text);
    j->text = out->p;
    j->n = out->len;
}

/* Navigation data that was uploaded. Written anew, so that nothing is stored that the reader passed over. */
static void check_nav(sb_job *j)
{
    slice t = slice_make(j->text, j->n);
    const sbx_nav *nav;
    char why[SB_WHY_MAX];
    buf out;
    int rc;
    if (!sbx_nav_is_file(t)) {
        fail(j, "%s", TL(j->lang, server_sweatbox_upload_no_navdata));
        return;
    }
    if (sbx_nav_read(t, &nav, j->lang, why, sizeof why) != 0) {
        fail(j, "%s", why);
        return;
    }
    sbx_nav_get_about(nav, &j->about);
    buf_init(&out, V2_SBX_NAVDATA_MAX);
    rc = sbx_nav_write(nav, &out);
    sbx_nav_drop(nav);
    if (rc != 0 || out.err || out.len == 0) {
        buf_free(&out);
        fail(j, "%s", TL(j->lang, server_sweatbox_out_of_memory));
        return;
    }
    take_out(j, &out);
    v2s_strcpy(j->f.icao, sizeof j->f.icao, j->about.icao);
    v2s_strcpy(j->f.cycle, sizeof j->f.cycle, j->about.cycle);
    v2s_strcpy(j->f.from, sizeof j->f.from, j->about.from);
    v2s_strcpy(j->f.to, sizeof j->f.to, j->about.to);
    v2s_strcpy(j->f.source, sizeof j->f.source, j->about.source);
}

/* An upload: read it in any format, and write openfsd's. */
static void run_check(sb_job *j, store *db)
{
    sbx_format fmt = sbx_format_of(slice_make(j->text, j->n));
    int airport = fmt == SBX_FMT_AIRPORT || fmt == SBX_FMT_APT, wanted = j->kind == V2_SBX_F_AIRPORT;
    buf out;
    if (j->kind == V2_SBX_F_NAVDATA) {
        check_nav(j);
        return;
    }
    if (sbx_nav_is_file(slice_make(j->text, j->n))) {
        fail(j, "%s", TL(j->lang, server_sweatbox_upload_is_navdata));
        return;
    }
    j->fmt = fmt;
    if (fmt == SBX_FMT_UNKNOWN) {
        fail(j, "%s", wanted ? TL(j->lang, server_sweatbox_upload_no_airport)
                             : TL(j->lang, server_sweatbox_upload_no_scenario));
        return;
    }
    if (airport != wanted) {
        fail(j, "%s", wanted ? TL(j->lang, server_sweatbox_upload_is_scenario)
                             : TL(j->lang, server_sweatbox_upload_is_airport));
        return;
    }
    parse(j);
    if (j->rc != 0) {
        first_issue(j, TL(j->lang, server_sweatbox_upload_unreadable));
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
            char why[SB_WHY_MAX];
            if (sb_lib_file_read(db, &j->old, &p, &n, j->lang, why, sizeof why) == 0 &&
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
        fail(j, "%s", TL(j->lang, server_sweatbox_upload_large_native));
        return;
    }
    take_out(j, &out);
    if (!is_text(j->text, j->n))
        fail(j, "%s", TL(j->lang, server_sweatbox_upload_no_text));
}

static void run_write(sb_job *j, store *db)
{
    char key[64], row[64], meta[SB_META_MAX];
    size_t parts = 0;
    int begun = 0;
    rows r;
    memset(&r, 0, sizeof r);
    if (a32_load(j->quit) != 0)
        goto failed;
    digest_of(j->text, j->n, j->f.digest);
    j->f.size = (uint32_t)j->n;
    if (j->kind == V2_SBX_F_NAVDATA) {
        size_t n = stored_size(j->kind, j->n);
        char *p = malloc(n);
        if (p == NULL)
            goto failed;
        (void)base64_encode((const unsigned char *)j->text, j->n, p, 0);
        free(j->text);
        j->text = p;
        j->n = n;
    }
    data_prefix(key, sizeof key, DATA_KEY, j->f.slot, 0, 0);
    slot_key(row, sizeof row, j->f.slot);
    unfinished(meta, sizeof meta, j->edge);
    begun = store_config_set(db, row, meta) == 0;
    /* Rows of a file that was here and longer would come after this one's. */
    if (!begun || store_config_prefix(db, key, count_full, &r) != 0 || rows_write(db, key, j->text, j->n, &parts, j->quit) != 0 ||
        rows_clear(db, key, parts, r.parts, j->quit) != 0)
        goto failed;
    j->f.chunks = (uint32_t)parts;
    meta_write(&j->f, meta, sizeof meta);
    if (store_config_set(db, row, meta) != 0)
        goto failed;
    if (j->old.used)
        slot_empty(db, &j->old, j->edge, j->quit);
    return;
failed:
    if (begun) {
        j->f.chunks = (uint32_t)(parts > r.parts ? parts : r.parts);
        slot_empty(db, &j->f, j->edge, j->quit);
    }
    fail(j, "%s", a32_load(j->quit) != 0 ? TL(j->lang, server_sweatbox_upload_stopping) : TL(j->lang, server_sweatbox_upload_write_failed));
}

/* What a stop or a breakdown left of a file in a slot. */
static void run_clean(sb_job *j, store *db)
{
    char row[64], data[64], mark[16], there[SB_META_MAX];
    size_t i;
    rows r;
    slot_key(row, sizeof row, j->slot);
    data_prefix(data, sizeof data, DATA_KEY, j->slot, 0, 0);
    unfinished(mark, sizeof mark, j->edge);
    memset(&r, 0, sizeof r);
    if (store_config_prefix(db, data, count_full, &r) != 0)
        return;
    for (i = 0; i <= r.parts; i += 16u) {
        if (store_config_get(db, row, there, sizeof there) != 0 || strcmp(there, mark) != 0) /* another server has taken it */
            return;
        if (rows_clear(db, data, i, i + 16u < r.parts ? i + 16u : r.parts, j->quit) != 0)
            return;
    }
    (void)store_config_set(db, row, "");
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
    data_prefix(key, cap, area == 1 ? RUND_KEY : RUNE_KEY, edge, 1, slot);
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
    return from < r.parts ? rows_clear(db, data, from, r.parts, NULL) : 0;
}

/* *old: where the bytes from before are, which are nobody's now; 0: there are none. */
static int put_one(store *db, unsigned edge, kept *k, struct sb_put *q, unsigned *old)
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
    if (rows_write(db, data, q->text, q->n, &parts, NULL) != 0 || run_bytes_clear(db, edge, slot, area, parts) != 0 ||
        store_config_set(db, key, q->head) != 0)
        return -1; /* the one before it, if any, is as it was */
    q->slot = (int)slot;
    k->area[slot] = (uint8_t)area;
    *old = was == 1 || was == 2 ? was : 0;
    return 0;
}

static void run_put_away(sb_job *j, store *db)
{
    kept k;
    size_t i;
    unsigned old[RUN_SLOTS];
    int readable = kept_read(db, j->edge, 0, &k) == 0;
    memset(old, 0, sizeof old);
    for (i = 0; i < j->nput; i++)
        if (!readable || put_one(db, j->edge, &k, &j->put[i], &old[i < RUN_SLOTS ? i : 0]) != 0)
            j->put[i].rc = -1;
    for (i = 0; i < j->nput && i < RUN_SLOTS; i++) /* when all of them are safe */
        if (old[i] != 0)
            (void)run_bytes_clear(db, j->edge, (unsigned)j->put[i].slot, old[i], 0);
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
    slice f;
    (void)next_field(&r); /* where its bytes are */
    if (copy_field(ss->name, sizeof ss->name, next_field(&r)) != 0 ||
        copy_field(ss->owner, sizeof ss->owner, next_field(&r)) != 0 ||
        slice_to_int(next_field(&r), 0, 0x7fffffff, &ss->owner_cid) != 0 ||
        slice_to_int(next_field(&r), 100000, 199999, &khz) != 0 ||
        copy_field(ss->airport, sizeof ss->airport, next_field(&r)) != 0)
        return -1;
    ss->khz = sb_channel_khz((uint32_t)khz);
    while (r.n > 0) {
        f = next_field(&r);
        if (slice_has_prefix(f, "p")) /* the last one, of an older server: whose navigation data its aircraft had plans from */
            break;
        if (ss->nallowed < SB_MAX_ALLOWED && slice_to_int(f, 1, 0x7fffffff, &cid) == 0)
            ss->allowed[ss->nallowed++] = cid;
    }
    return 0;
}

static sb_moved *moved_of(sb_job *j, const char *head);

/* One of them read: q->made, or why not in q->err. */
static void bring_one(sb_job *j, store *db, struct sb_put *q, unsigned area)
{
    char data[64];
    sb_sess *ss = NULL;
    if (q->from == NULL && area > 2) {
        v2s_strcpy(q->err, sizeof q->err, TE(server_sweatbox_log_other_version));
        return;
    }
    if (q->from != NULL) { /* newer than what is in the store */
        free(q->head);
        q->head = q->from->head;
        q->text = q->from->text;
        q->n = q->from->n;
        q->from->head = q->from->text = NULL;
    } else {
        run_bytes(data, sizeof data, j->edge, (unsigned)q->slot, area);
    }
    if (q->from == NULL && rows_read(db, data, RUN_MAX, &q->text, &q->n) != 0) {
        v2s_strcpy(q->err, sizeof q->err, TE(server_sweatbox_log_bytes_unreadable));
    } else if ((ss = sb_sess_make(j->seed + (unsigned)q->slot, j->max_aircraft, j->lang)) == NULL) {
        v2s_strcpy(q->err, sizeof q->err, TE(server_sweatbox_log_no_memory));
    } else if (head_read(q->head, ss) != 0) {
        v2s_strcpy(q->err, sizeof q->err, TE(server_sweatbox_log_damaged));
    } else if ((q->from == NULL || q->n > 0) && sess_load(ss, slice_make(q->text, q->n), db, NULL, j->lang, &q->has, &q->nhas, q->err, sizeof q->err) != 0) {
        if (q->err[0] == '\0')
            v2s_strcpy(q->err, sizeof q->err, TE(server_sweatbox_log_damaged));
    } else {
        uint32_t k;
        q->made = ss;
        sbx_sim_set_paused(ss->sim, q->from == NULL || !q->from->ran);
        for (k = 0; q->from != NULL && q->from->ran && k < q->from->steps; k++)
            sbx_sim_step(ss->sim); /* where they would be by now, and where others see them */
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
    sb_moved *m;
    if (kept_read(db, j->edge, 1, &k) != 0 || (j->put = calloc(RUN_SLOTS + j->nmoved, sizeof *j->put)) == NULL) {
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
        q->from = q->head != NULL ? moved_of(j, q->head) : NULL;
        if (made >= j->max_sessions)
            v2s_strcpy(q->err, sizeof q->err, TE(server_sweatbox_log_no_room));
        else
            bring_one(j, db, q, k.area[i]);
        made += q->made != NULL;
    }
    while (made < j->max_sessions && (m = moved_of(j, NULL)) != NULL) { /* those that have no row yet */
        struct sb_put *q = &j->put[j->nput++];
        q->slot = -1;
        q->from = m;
        bring_one(j, db, q, 0);
        made += q->made != NULL;
    }
}

static void job_run(v2s_job *vj)
{
    sb_job *j = (sb_job *)vj;
    store *db = v2s_db(vj->v);
    if (j->what == J_FIND || j->what == J_PLACES || (j->what == J_LAYOUT && j->got[0].from == V2_SBX_FROM_SERVER)) {
        sb_apt_work(j, db);
        return;
    }
    if (db == NULL) {
        fail(j, "%s", TL(j->lang, server_sweatbox_file_no_store));
        return;
    }
    switch (j->what) {
    case J_INDEX: run_index(j, db); break;
    case J_READ: run_read(j, db); break;
    case J_CHECK: run_check(j, db); break;
    case J_WRITE: run_write(j, db); break;
    case J_REMOVE: slot_empty(db, &j->old, j->edge, j->quit); break;
    case J_CLEAN: run_clean(j, db); break;
    case J_CONFIG:
        if (store_config_set(db, j->key, j->value) != 0)
            fail(j, "%s", TL(j->lang, server_sweatbox_power_not_stored));
        break;
    case J_PUT_AWAY: run_put_away(j, db); break;
    case J_BRING_BACK: run_bring_back(j, db); break;
    case J_FORGET: run_forget(j, db); break;
    case J_LAYOUT: sb_apt_work(j, db); break;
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

/* Before all that wait. */
static void submit_first(sbox *b, sb_lane *l, sb_job *j)
{
    if (!l->busy || b->v->stopping || l->first == NULL) {
        submit_to(b, l, j);
        return;
    }
    j->next = l->first;
    l->first = j;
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

sb_job *sb_lib_job(const sbox *b, int what, const sb_client *c) { return job_new(b, (uint8_t)what, c); }
void sb_lib_digest(const char *p, size_t n, char out[17]) { digest_of(p, n, out); }
void sb_lib_submit(sbox *b, sb_lane *l, sb_job *j)
{
    if (l != NULL)
        submit_to(b, l, j);
    else
        submit(b, j);
}

static void submit_write(sbox *b, sb_job *j) { submit_to(b, &b->writes, j); }
static void next_write(sbox *b) { next_of(b, &b->writes); }

static int same_file(const sb_file *a, const sb_file *b)
{
    return a->kind == b->kind && strcmp(a->name, b->name) == 0 && strcmp(a->digest, b->digest) == 0 &&
           a->changed == b->changed && a->cid == b->cid && a->chunks == b->chunks && strcmp(a->icao, b->icao) == 0;
}

/* Those who knew of it hear that it is gone. Navigation data is known by its name and who stored it, the others by their name. */
static void file_gone(sbox *b, sb_file *f)
{
    const sb_file was = *f;
    sb_file *other;
    sb_tomb *t;
    memset(f, 0, sizeof *f);
    if (was.kind != V2_SBX_F_NAVDATA && (other = sb_lib_find(b, was.kind, was.name, 0)) != NULL) {
        if (other->cid != was.cid) /* not the new one in its place, but another that was behind it (twins) */
            other->chg = ++b->seq;
        return;
    }
    t = sb_gone(&b->gone, ++b->seq, V2_SBX_K_FILE_GONE, 0, was.kind, was.name);
    t->cid = was.cid;
    if (was.kind == V2_SBX_F_NAVDATA && (other = sb_lib_find_of(b, was.name, was.cid)) != NULL)
        other->chg = ++b->seq; /* the one in its place: after it */
}

static void nav_get(sbox *b, sb_sess *ss, const sb_file *f);

/* There is other navigation data now. Sessions that have none get it by themselves, unless somebody turned it off; the others
 * go on with what they have. */
static void nav_came(sbox *b)
{
    sb_sess *ss;
    for (ss = b->ss; ss; ss = ss->next) {
        const sbx_apt *a = sbx_sim_airport(ss->sim);
        const sb_file *f = a != NULL && ss->nav == NULL && !ss->nav_wait && !ss->nav_off ? sb_lib_nav_for(b, a->icao) : NULL;
        if (f != NULL)
            nav_get(b, ss, f);
    }
}

/* Is it the same one, for whoever knows the first? */
static int in_place(const sb_file *was, const sb_file *now)
{
    return now->used && now->kind == was->kind && strcmp(now->name, was->name) == 0 &&
           (now->kind != V2_SBX_F_NAVDATA || now->cid == was->cid);
}

/* Two files of which there can be only one. */
static int twins(const sb_file *a, const sb_file *b)
{
    if (a->used != 1 || b->used != 1 || a->kind != b->kind)
        return 0;
    if (is_world(a) || is_world(b))
        return is_world(a) && is_world(b);
    if (!sb_same(a->name, b->name))
        return 0;
    if (a->kind == V2_SBX_F_NAVDATA)
        return a->cid == b->cid;
    /* An older server of the group does not see the saved sessions in SB_OWN_SLOTS, and lets somebody else have such a name:
     * neither is thrown away for the other. */
    return a->cid == b->cid || (a->slot < SB_SLOTS) == (b->slot < SB_SLOTS);
}

/* Slots with something in them that this server did not finish. */
static void clean_up(sbox *b, const sb_file *there)
{
    size_t i;
    for (i = 0; i < SB_ALL_SLOTS; i++) {
        sb_job *j;
        if (there[i].used != UNFINISHED || b->files[i].used != 0 || (j = job_new(b, J_CLEAN, NULL)) == NULL)
            continue;
        j->slot = (unsigned)i;
        memset(&b->files[i], 0, sizeof b->files[i]);
        b->files[i].used = 2; /* nobody takes it before that */
        submit_write(b, j);
    }
}

static void index_done(sbox *b, sb_job *j)
{
    int first = !b->ready, clean = 0, airports = 0, nav = 0;
    size_t i, k;
    b->index_job = 0;
    if (j->rc != 0) {
        if (!b->ready)
            log_warn(TE(server_sweatbox_log_store));
        b->index_again = 1;
        b->next_index_us = v2s_clock_us(b->v) + INDEX_AGAIN_US;
        return;
    }
    /* Two of one name (a stop between storing the new one and emptying the
     * old one, or two servers at once): the newer one counts. */
    for (i = 0; i < SB_ALL_SLOTS; i++)
        for (k = i + 1u; j->files[i].used && k < SB_ALL_SLOTS; k++)
            if (twins(&j->files[i], &j->files[k])) {
                if (j->files[k].changed > j->files[i].changed) {
                    j->files[i].used = 0;
                    break;
                }
                j->files[k].used = 0;
            }
    if (!b->writes.busy && j->wrote == b->wrote) { /* else what was written meanwhile would be lost sight of: again later */
        for (i = 0; i < SB_ALL_SLOTS; i++) {
            sb_file *f = &b->files[i];
            if (f->used == 2 || (f->used == j->files[i].used && (!f->used || same_file(f, &j->files[i]))))
                continue;
            if (f->used == 1 && !in_place(f, &j->files[i]))
                file_gone(b, f);
            if (j->files[i].used == 1) {
                *f = j->files[i];
                f->chg = ++b->seq;
                airports |= f->kind == V2_SBX_F_AIRPORT;
                nav |= f->kind == V2_SBX_F_NAVDATA;
            }
        }
        if (nav)
            nav_came(b);
        if (airports)
            sb_apt_library_changed(b);
        clean = first; /* later there is nothing: what this server writes now is on its way, and not from before */
    } else {
        b->index_again = 1;
    }
    if (j->min_rating > 0)
        sb_set_rating(b, j->min_rating);
    if (!b->ready) {
        b->stored_on = j->on == 1;
        sb_started(b);
    } else if (j->on >= 0) {
        (void)sb_switch(b, j->on);
    }
    if (clean && !b->stopping) /* behind the sessions that were brought back just now */
        clean_up(b, j->files);
}

void sb_lib_index(sbox *b)
{
    sb_job *j;
    b->index_again = 0;
    b->next_index_us = v2s_clock_us(b->v) + INDEX_AGAIN_US;
    if (b->index_job || (j = job_new(b, J_INDEX, NULL)) == NULL)
        return;
    b->index_job = 1;
    j->wrote = b->wrote;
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
    text_lang lang = c->lang;
    int left;
    sb_text t;
    size_t i, shown = 0;
    sbt_init(&t);
    if (j->kind == V2_SBX_F_NAVDATA) {
        if (j->about.icao[0] != '\0')
            sbt_put(&t, TL(lang, server_sweatbox_upload_read_navdata_near), j->about.icao, (int)j->about.points, (int)j->about.airways,
                    (int)j->about.airports);
        else
            sbt_put(&t, TL(lang, server_sweatbox_upload_read_navdata), (int)j->about.points, (int)j->about.airways, (int)j->about.airports);
        up_line(b, c, j->id, V2_SBX_R_LINE, t.s);
        if (sb_nav_over(b, j->f.to)) {
            sbt_init(&t);
            sbt_put(&t, TL(lang, server_sweatbox_upload_navdata_over), j->f.cycle, j->f.to);
            up_line(b, c, j->id, V2_SBX_R_LINE, t.s);
        }
        return;
    }
    if (j->fmt == SBX_FMT_AIR && j->named > 0) /* only an .air has places without names */
        sbt_put(&t, TNL(lang, server_sweatbox_upload_read_air_named, j->named), j->named);
    else
        sbt_put(&t, "%s", j->fmt == SBX_FMT_AIR        ? TL(lang, server_sweatbox_upload_read_air)
                          : j->fmt == SBX_FMT_APT      ? TL(lang, server_sweatbox_upload_read_apt)
                          : j->fmt == SBX_FMT_SCENARIO ? TL(lang, server_sweatbox_upload_read_scenario)
                                                       : TL(lang, server_sweatbox_upload_read_airport));
    up_line(b, c, j->id, V2_SBX_R_LINE, t.s);
    for (i = 0; i < j->issues.n && shown < 5u; i++) {
        const sbx_issue *x = &j->issues.v[i];
        if (x->severity == SBX_INFO)
            continue;
        put_issue(&t, lang, x);
        up_line(b, c, j->id, V2_SBX_R_LINE, t.s);
        shown++;
    }
    left = j->issues.errors + j->issues.warnings - (int)shown;
    if (left > 0) {
        sbt_init(&t);
        sbt_put(&t, TNL(lang, server_sweatbox_upload_more_issues, left), left);
        up_line(b, c, j->id, V2_SBX_R_LINE, t.s);
    }
}

/* Room for a file of a kind with n bytes in the store in place of old: 0 and a slot, or why not. whole: navigation data of the
 * whole world. */
static int make_room(sbox *b, int cid, int admin, const sb_file *old, int kind, int whole, size_t n, unsigned *slot,
                     text_lang lang, char *err, size_t cap)
{
    size_t total = 0, own = 0, files = 0, max = (size_t)b->v->cfg.sweatbox_lib_mb * 1024u * 1024u, i;
    size_t first = whole ? SB_ALL_SLOTS - SB_WORLD_SLOTS : kind == V2_SBX_F_NAVDATA ? SB_SLOTS : 0;
    size_t end = first + (whole ? SB_WORLD_SLOTS : kind == V2_SBX_F_NAVDATA ? SB_NAV_SLOTS : SB_SLOTS);
    unsigned nfree = 0, pick;
    uint32_t r = 0;
    for (i = 0; i < SB_ALL_SLOTS; i++) {
        const sb_file *f = &b->files[i];
        int here = i >= first && i < end;
        if (!f->used) {
            nfree += here ? 1u : 0u;
            continue;
        }
        if (f == old)
            continue;
        total += stored_size(f->kind, f->size);
        if (f->cid == cid && !is_world(f)) {
            own += stored_size(f->kind, f->size);
            files += here ? 1u : 0u;
        }
    }
    if (total + n > max || nfree == 0) {
        v2s_strcpy(err, cap, TL(lang, server_sweatbox_upload_server_full));
        return -1;
    }
    if (!admin && !whole && (own + n > max / 8u || files >= (end - first) / MAX_FILES_SHARE)) {
        v2s_strcpy(err, cap, TL(lang, server_sweatbox_upload_share_full));
        return -1;
    }
    /* Not simply the first one: servers of a group that store at the same time
     * should not both take it. */
    if (b->v->cfg.random)
        b->v->cfg.random(b->v->cfg.random_ud, &r, sizeof r);
    else
        (void)crypto_random(&r, sizeof r);
    pick = r % nfree;
    for (i = first; i < end; i++)
        if (!b->files[i].used && pick-- == 0) {
            *slot = (unsigned)i;
            return 0;
        }
    return -1;
}

/* May this account write so much now? */
static int store_allowance(sb_client *c, size_t n)
{
    if (c->acct->store_bytes < (double)n)
        return 0;
    c->acct->store_bytes -= (double)n;
    return 1;
}

/* A checked file into the library: the job j becomes the write. 0, or -1 with
 * j->err. */
static int store_file(sbox *b, sb_client *c, sb_job *j, int cid, int admin, const char *owner)
{
    int whole = j->kind == V2_SBX_F_NAVDATA && j->f.icao[0] == '\0';
    sb_file *old = whole ? world_file(b) : j->kind == V2_SBX_F_NAVDATA ? sb_lib_find_of(b, j->name, cid) : sb_lib_find(b, j->kind, j->name, cid);
    const sb_file *not_mine = admin ? NULL : taken(b, j->kind, j->name, cid);
    size_t takes = stored_size(j->kind, j->n);
    unsigned slot;
    memset(&j->old, 0, sizeof j->old);
    if (not_mine != NULL) {
        fail(j, TL(j->lang, server_sweatbox_upload_name_taken), not_mine->owner);
        return -1;
    }
    if (whole && old != NULL && !admin && old->cid != cid && later(old, &j->f) > 0) { /* not by a slip: everybody uses it */
        fail(j, TL(j->lang, server_sweatbox_upload_navdata_older), old->cycle, old->owner);
        return -1;
    }
    if (make_room(b, cid, admin, old, j->kind, whole, takes, &slot, j->lang, j->err, sizeof j->err) != 0)
        return -1;
    if (c != NULL && !store_allowance(c, whole ? SB_STORE_WORLD : takes)) {
        fail(j, "%s", TL(j->lang, server_sweatbox_upload_too_fast));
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

/* The bytes of an upload are not in memory any more. */
static void let_go(sbox *b, sb_job *j)
{
    b->up_bytes -= j->held;
    j->held = 0;
}

static void check_done(sbox *b, sb_job *j)
{
    sb_client *c = sb_client_find(b, j->client);
    if (c == NULL) { /* it left: nobody waits for it */
        let_go(b, j);
        sb_job_free(j);
        return;
    }
    if (b->stopping && j->rc == 0)
        fail(j, "%s", TL(j->lang, server_sweatbox_upload_stopping));
    if (j->rc == 0) {
        report(b, c, j);
        if (!sb_may_operate(b, c)) {
            fail(j, "%s", TL(j->lang, server_sweatbox_upload_account));
        } else if (store_file(b, c, j, c->cid, c->max_rating >= SB_ADMIN, c->label) == 0) {
            return;
        }
    }
    c->storing = 0;
    b->st.uploads_refused++;
    up_line(b, c, j->id, V2_SBX_R_ERROR, j->err);
    let_go(b, j);
    sb_job_free(j);
}

/* There is one set for the whole world: two were on their way at the same time, and this one came last. */
static void only_world(sbox *b, const sb_file *f)
{
    size_t i;
    for (i = 0; i < SB_ALL_SLOTS; i++) {
        sb_file *was = &b->files[i];
        sb_job *j;
        if (was == f || !is_nav(was) || !is_world(was) || (j = job_new(b, J_REMOVE, NULL)) == NULL)
            continue;
        j->old = *was;
        file_gone(b, was);
        was->used = 2; /* until its rows are empty */
        was->slot = (uint16_t)i;
        submit_write(b, j);
    }
}

static void write_done(sbox *b, sb_job *j)
{
    sb_client *c = sb_client_find(b, j->client);
    sb_file *f = &b->files[j->f.slot];
    sb_text t;
    let_go(b, j);
    if (j->rc != 0) {
        memset(f, 0, sizeof *f);
    } else {
        *f = j->f;
        f->used = 1;
        f->chg = ++b->seq;
        if (j->old.used && b->files[j->old.slot].used == 1 && same_file(&b->files[j->old.slot], &j->old))
            file_gone(b, &b->files[j->old.slot]);
        log_info(SB_BY_FILE(f->kind, TE(server_sweatbox_log_stored_airport), TE(server_sweatbox_log_stored_scenario),
                            TE(server_sweatbox_log_stored_saved), TE(server_sweatbox_log_stored_navdata)), f->owner, f->name, (unsigned)f->size);
        if (is_world(f))
            only_world(b, f);
        if (f->kind == V2_SBX_F_NAVDATA)
            nav_came(b);
        else if (f->kind == V2_SBX_F_AIRPORT)
            sb_apt_library_changed(b);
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
            if (j->kind == V2_SBX_F_NAVDATA)
                sbt_put(&t, TL(j->lang, server_sweatbox_upload_stored_navdata), j->name, j->name);
            else
                sbt_put(&t, j->kind == V2_SBX_F_AIRPORT ? TL(j->lang, server_sweatbox_upload_stored_airport)
                                                        : TL(j->lang, server_sweatbox_upload_stored_scenario), j->name);
            up_line(b, c, j->id, V2_SBX_R_OK, t.s);
        }
    } else if (j->client == 0) {
        sb_autosaved(b, j->ss, j->rc == 0, j->err);
    } else {
        if (j->rc == 0 && c != NULL) {
            sbt_init(&t);
            sbt_put(&t, TL(j->lang, server_sweatbox_file_saved_as), j->name, j->name);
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
    if ((j = job_new(b, J_PUT_AWAY, NULL)) == NULL || (j->put = calloc(b->nss, sizeof *j->put)) == NULL) {
        sb_job_free(j);
        log_warn(TE(server_sweatbox_log_keep_no_memory));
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
        if (sbx_sim_save_with(ss->sim, &out, sb_apt_name_library, ss) != 0 || out.err || !is_text(out.p, out.len) ||
            (q->head = malloc(t.n + 1u)) == NULL) {
            log_warn(TE(server_sweatbox_log_keep_not), (unsigned)ss->id, ss->name);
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
    if (a32_load(&b->quit) != 0)
        submit_first(b, &b->writes, j); /* there is not much time */
    else
        submit_write(b, j);
}

/* ---- to the server that comes next (held.c) ---- */

enum { M_HEAD = 1, M_TEXT, M_ID, M_RAN, M_WAS, M_MISSED };
#define MOVED_STEPS_MAX 300u /* a minute: more than anybody is away for without being told */

void v2s_sbx_put(v2srv *v, buf *out)
{
    const sbox *b = v->sbx;
    sb_sess *ss;
    size_t k;
    if (b == NULL || !b->on)
        return;
    v2s_sbx_listen(v); /* their last words */
    for (k = 0; k < b->ncl; k++)
        if (b->cl[k]->v2 && b->cl[k]->watch)
            v2s_trainer_record(out, b->cl[k]->id, b->cl[k]->cur, b->cl[k]->at_apt, b->cl[k]->radio_khz);
    for (ss = b->ss; ss; ss = ss->next) {
        sbx_sim_state st;
        sb_text t;
        buf text, rec;
        unsigned i;
        int none = sbx_sim_airport(ss->sim) == NULL; /* it was just opened: nothing in it yet */
        buf_init(&text, RUN_MAX);
        buf_init(&rec, RUN_MAX + 4096u);
        put_away_text(ss, &t);
        sbx_sim_get_state(ss->sim, &st);
        if (none || (sbx_sim_save_with(ss->sim, &text, sb_apt_name_library, ss) == 0 && !text.err &&
                     is_text(text.p, text.len))) {
            v2s_f_bytes(&rec, M_HEAD, t.s, t.n);
            v2s_f_bytes(&rec, M_TEXT, text.p, text.len);
            v2s_f_num(&rec, M_ID, ss->id);
            v2s_f_num(&rec, M_RAN, b->stopping ? ss->ran : !st.paused);
            if (v->away != V2_AWAY_STAYS)
                v2s_f_num(&rec, M_MISSED, v2s_now_ms(v) - v->away_ms);
            for (i = 0; i < sizeof ss->was / sizeof ss->was[0]; i++) {
                uint8_t w[12];
                if (ss->was[i].cid == 0)
                    continue;
                w[0] = (uint8_t)((uint32_t)ss->was[i].cid >> 24);
                w[1] = (uint8_t)((uint32_t)ss->was[i].cid >> 16);
                w[2] = (uint8_t)((uint32_t)ss->was[i].cid >> 8);
                w[3] = (uint8_t)ss->was[i].cid;
                memcpy(w + 4, ss->was[i].at, 8);
                v2s_f_bytes(&rec, M_WAS, w, sizeof w);
            }
            if (!rec.err)
                v2s_training_record(out, &rec);
        }
        buf_free(&text);
        buf_free(&rec);
    }
}

void sb_moved_free(sb_moved *m, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        free(m[i].head);
        free(m[i].text);
    }
    free(m);
}

static char *copy_text(slice f)
{
    char *p = malloc(f.n + 1u);
    if (p != NULL) {
        memcpy(p, f.p, f.n);
        p[f.n] = '\0';
    }
    return p;
}

void v2s_sbx_take(v2srv *v, slice fields, uint64_t ago_ms)
{
    sbox *b = v->sbx;
    sb_moved *m;
    uint8_t tag;
    slice f;
    if (b == NULL || b->on || b->nmoved >= RUN_SLOTS || (m = realloc(b->moved, (b->nmoved + 1u) * sizeof *m)) == NULL)
        return;
    b->moved = m;
    m += b->nmoved;
    memset(m, 0, sizeof *m);
    while (v2s_field(&fields, &tag, &f)) {
        const uint8_t *p = (const uint8_t *)f.p;
        if (tag == M_HEAD && m->head == NULL)
            m->head = copy_text(f);
        else if (tag == M_TEXT && m->text == NULL && f.n <= RUN_MAX && (m->text = copy_text(f)) != NULL)
            m->n = f.n;
        else if (tag == M_ID && f.n == 8u)
            m->id = (uint32_t)p[4] << 24 | (uint32_t)p[5] << 16 | (uint32_t)p[6] << 8 | p[7];
        else if (tag == M_RAN)
            m->ran = 1;
        else if (tag == M_MISSED && f.n == 8u)
            ago_ms += (uint32_t)p[4] << 24 | (uint32_t)p[5] << 16 | (uint32_t)p[6] << 8 | p[7];
        else if (tag == M_WAS && f.n == 12u && m->nwas < sizeof m->was / sizeof m->was[0]) {
            m->was[m->nwas].cid = (int)(((uint32_t)p[0] & 0x7fu) << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]);
            memcpy(m->was[m->nwas].at, p + 4, 8);
            m->was[m->nwas++].at[7] = '\0';
        }
    }
    if (m->head == NULL) {
        free(m->text);
        return;
    }
    m->steps = ago_ms / SBX_STEP_MS < MOVED_STEPS_MAX ? (uint32_t)(ago_ms / SBX_STEP_MS) : MOVED_STEPS_MAX;
    b->nmoved++;
    b->coming = 1;
    b->coming_ms = v2s_now_ms(v);
}

void v2s_sbx_take_trainer(v2srv *v, slice f)
{
    sbox *b = v->sbx;
    const uint8_t *p = (const uint8_t *)f.p;
    sb_trainer *t;
    unsigned i;
    if (b == NULL || b->on || f.n != 24u || (t = realloc(b->trainers, (b->ntrainers + 1u) * sizeof *t)) == NULL)
        return;
    b->trainers = t;
    t += b->ntrainers++;
    memset(t, 0, sizeof *t);
    for (i = 0; i < 8; i++)
        t->id = t->id << 8 | p[i];
    for (i = 8; i < 12; i++)
        t->cur = t->cur << 8 | p[i];
    memcpy(t->at, p + 12, 8);
    t->at[7] = '\0';
    for (i = 20; i < 24; i++)
        t->khz = t->khz << 8 | p[i];
}

/* The same session: name, owner and the owner's CID, after where its bytes are. */
static int same_head(const char *a, const char *b)
{
    slice x = slice_cstr(a), y = slice_cstr(b);
    int i;
    (void)next_field(&x);
    (void)next_field(&y);
    for (i = 0; i < 3; i++)
        if (!slice_eq(next_field(&x), next_field(&y)))
            return 0;
    return 1;
}

static sb_moved *moved_of(sb_job *j, const char *head)
{
    size_t i;
    for (i = 0; i < j->nmoved; i++)
        if (!j->moved[i].used && (head == NULL || same_head(j->moved[i].head, head))) {
            j->moved[i].used = 1;
            return &j->moved[i];
        }
    return NULL;
}

static void put_away_done(sb_job *j)
{
    size_t i, n = 0;
    for (i = 0; i < j->nput; i++) {
        if (j->put[i].rc == 0)
            n++;
        else
            log_warn(TE(server_sweatbox_log_keep_failed), j->put[i].name, RUN_SLOTS);
    }
    if (n > 0)
        log_info(TE(server_sweatbox_log_kept), (unsigned long)n);
}

/* Its session has ended for good. */
void sb_lib_forget(sbox *b, sb_sess *ss)
{
    sb_job *j;
    if (ss->kept == 0 || (j = job_new(b, J_FORGET, NULL)) == NULL)
        return;
    j->slot = (unsigned)ss->kept - 1u;
    ss->kept = 0;
    submit_write(b, j);
}

void sb_lib_bring_back(sbox *b)
{
    sb_job *j = job_new(b, J_BRING_BACK, NULL);
    if (j == NULL)
        return;
    j->on_n = ++b->on_n;
    j->moved = b->moved;
    j->nmoved = b->nmoved;
    b->moved = NULL;
    b->nmoved = 0;
    j->max_sessions = b->v->cfg.sweatbox_sessions;
    submit_write(b, j); /* after one that puts away */
}

static void bring_back_done(sbox *b, sb_job *j)
{
    size_t i, n = 0, on = 0;
    sb_sess *ss;
    if (b->coming == 1)
        b->coming = 2;
    if (!b->on || b->stopping || j->on_n != b->on_n) /* off again: they stay where they are */
        return;
    if (j->rc != 0)
        log_warn(TE(server_sweatbox_log_back_unreadable));
    for (i = 0; i < j->nput; i++) {
        struct sb_put *q = &j->put[i];
        ss = q->made;
        q->made = NULL;
        if (ss != NULL && q->from != NULL)
            ss->want_id = q->from->id;
        if (ss != NULL && (ss = sb_sess_open(b, NULL, NULL, ss, q->err, sizeof q->err)) != NULL) {
            char name[V2_SBX_FILENAME_MAX + 1];
            v2s_strcpy(name, sizeof name, ss->airport);
            sb_apt_adopt(ss, q->has, q->nhas);
            sb_sess_airport(ss, name);
        }
        if (ss == NULL) {
            char key[64];
            run_key(key, sizeof key, j->edge, q->slot >= 0 ? (unsigned)q->slot : 0u);
            log_warn(TE(server_sweatbox_log_back_not), key, q->err);
            continue;
        }
        if (q->from != NULL && q->from->nwas > 0)
            memcpy(ss->was, q->from->was, q->from->nwas * sizeof ss->was[0]);
        else
            ss->was[0].cid = ss->owner_cid;
        ss->more = 1; /* its aircraft go on the network over the next ticks */
        ss->kept = q->slot + 1;
        sb_lib_nav_back(b, ss);
        if (q->from != NULL)
            on++;
        else
            n++;
    }
    for (ss = b->ss; ss; ss = ss->next) /* when all have theirs again */
        sb_khz_check(b, ss);
    if (n > 0)
        log_info(TE(server_sweatbox_log_back), (unsigned long)n);
    if (on > 0)
        log_info(TE(server_sweatbox_log_back_running), (unsigned long)on);
}

/* ---- navigation data in use ----------------------------------------------------------------------- */

void sb_navset_drop(sb_navset *n)
{
    if (n == NULL || --n->refs > 0)
        return;
    sbx_nav_drop(n->nav);
    sb_blob_drop(n->file);
    free(n);
}

/* What a session uses already of this file: another reference, or NULL. */
static sb_navset *navset_of(const sbox *b, const sb_file *f)
{
    const sb_sess *ss;
    for (ss = b->ss; ss; ss = ss->next)
        if (ss->nav != NULL && strcmp(ss->nav->digest, f->digest) == 0) {
            ss->nav->refs++;
            return ss->nav;
        }
    return NULL;
}

/* A worker has read it (or could not: j->nav_err): j->navset. */
static void nav_ready(sbox *b, sb_job *j)
{
    j->nav_step = 2;
    if (j->navset != NULL || j->nav == NULL || (j->navset = navset_of(b, &j->nav_f)) != NULL)
        return;
    if ((j->navset = calloc(1, sizeof *j->navset)) == NULL) {
        v2s_strcpy(j->nav_err, sizeof j->nav_err, TL(j->lang, server_sweatbox_out_of_memory));
        return;
    }
    j->navset->refs = 1;
    memcpy(j->navset->digest, j->nav_f.digest, sizeof j->navset->digest);
    j->navset->nav = j->nav;
    j->nav = NULL;
    j->navset->file = sb_blob_take(j->nav_text, j->nav_n);
    j->nav_text = NULL;
    j->navset->about = j->about;
}

int sb_lib_read_nav(sbox *b, sb_job *j, const sb_file *f)
{
    j->nav_f = *f;
    if ((j->navset = navset_of(b, f)) != NULL) {
        j->nav_step = 2;
        return 0;
    }
    j->nav_step = 1;
    j->what = J_READ; /* it may have looked for an airport until now */
    submit_to(b, &b->reads, j);
    return 1;
}

/* file: what could not be had, NULL: what the session had before. */
static void nav_missing(sb_sess *ss, const char *file, const char *why)
{
    char name[V2_SBX_FILENAME_MAX + 1];
    const char *ref = sbx_sim_nav_name(ss->sim);
    ss->nav_gone = ref[0] != '\0';
    sb_nav_called(file != NULL ? file : ref, name);
    log_warn(TE(server_sweatbox_log_no_navdata), (unsigned)ss->id, ss->name, name, why);
}

/* This navigation data for a session that has none (yet). */
static void nav_get(sbox *b, sb_sess *ss, const sb_file *f)
{
    sb_navset *set = navset_of(b, f);
    sb_job *j;
    if (set != NULL) {
        sb_sess_nav(ss, set, f);
    } else if ((j = job_new(b, J_READ, NULL)) == NULL) {
        nav_missing(ss, f->name, TE(server_sweatbox_log_no_memory));
    } else {
        j->why = SB_FOR_BACK;
        j->ss = ss->id;
        j->nav_f = *f;
        j->nav_step = 1;
        ss->nav_wait = 1;
        submit_to(b, &b->reads, j);
    }
}

void sb_lib_nav_back(sbox *b, sb_sess *ss)
{
    const char *ref = sbx_sim_nav_name(ss->sim);
    const sbx_apt *a = sbx_sim_airport(ss->sim);
    const sb_file *f = ref[0] != '\0' ? sb_nav_ref_file(b, ref, a != NULL ? a->icao : "") : NULL;
    if (f != NULL)
        nav_get(b, ss, f);
    else if (ref[0] != '\0')
        nav_missing(ss, NULL, TE(server_sweatbox_log_navdata_deleted));
}

static void nav_back_done(sbox *b, sb_job *j)
{
    sb_sess *ss = sb_sess_find(b, j->ss);
    if (ss != NULL && ss->nav_wait) { /* else it has another one by now, or none */
        ss->nav_wait = 0;
        if (j->navset != NULL) {
            sb_sess_nav(ss, j->navset, &j->nav_f);
            j->navset = NULL;
        } else {
            nav_missing(ss, j->nav_f.name, j->nav_err);
        }
    }
    sb_job_free(j);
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
    case J_LAYOUT:
        next_of(b, &b->reads);
        sb_apt_work_done(b, j);
        return;
    case J_FIND:
    case J_PLACES: sb_apt_work_done(b, j); return;
    case J_READ:
        if (j->why != SB_FOR_GET) {
            next_of(b, &b->reads);
            if (j->nav_step == 1)
                nav_ready(b, j);
            if (j->why == SB_FOR_BACK)
                nav_back_done(b, j);
            else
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
                    sb_send_file(b, c, j->id, &j->f, blob);
            }
        }
        break;
    case J_WRITE:
        b->wrote++;
        write_done(b, j);
        next_write(b);
        break;
    case J_REMOVE:
        b->wrote++;
        if (b->files[j->old.slot].used == 2)
            memset(&b->files[j->old.slot], 0, sizeof b->files[0]);
        if ((c = sb_client_find(b, j->client)) != NULL)
            sb_answer(b, c, TL(c->lang, server_sweatbox_file_deleted));
        sb_job_over(b, j->client, NULL);
        next_write(b);
        break;
    case J_CLEAN:
        b->wrote++;
        memset(&b->files[j->slot], 0, sizeof b->files[0]);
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
            log_warn(TE(server_sweatbox_log_still_there));
        next_write(b);
        break;
    default: break;
    }
    sb_job_free(j);
}

/* ---- on the loop: what is asked for ------------------------------------------------------------- */

static void no_file(char *err, size_t cap, text_lang lang, int kind, const char *name)
{
    text_snprintf(err, cap, SB_BY_FILE(kind, TL(lang, server_sweatbox_file_no_airport),
                                       TL(lang, server_sweatbox_file_no_scenario),
                                       TL(lang, server_sweatbox_file_no_saved),
                                       TL(lang, server_sweatbox_file_no_navdata)), name);
}

int sb_lib_read(sbox *b, sb_client *c, int why, uint32_t id, int kind, const char *name, char *err, size_t cap)
{
    const sb_file *f = sb_lib_find(b, kind, name, c->cid);
    sb_job *j;
    if (f == NULL && kind == V2_SBX_F_AIRPORT) { /* EIDW may be the airport and not the file's name */
        size_t i;
        for (i = 0; i < SB_SLOTS && f == NULL; i++)
            if (b->files[i].used == 1 && b->files[i].kind == kind && b->files[i].icao[0] &&
                sb_same(b->files[i].icao, name))
                f = &b->files[i];
    }
    if (f == NULL && kind == V2_SBX_F_NAVDATA)
        f = nav_of(b, name, 0);
    if (f == NULL) {
        no_file(err, cap, c->lang, kind, name);
        return -1;
    }
    if (why == SB_FOR_GET && f->size > V2_SBX_NAVDATA_SMALL && !c->nav_world) {
        v2s_strcpy(err, cap, TL(c->lang, server_sweatbox_download_old_client));
        return -1;
    }
    if ((j = job_new(b, J_READ, c)) == NULL) {
        v2s_strcpy(err, cap, TL(c->lang, server_sweatbox_out_of_memory));
        return -1;
    }
    j->client = c->id;
    j->why = (uint8_t)why;
    j->id = id;
    j->ss = c->cur;
    j->kind = (uint8_t)kind;
    j->f = *f;
    v2s_strcpy(j->name, sizeof j->name, f->name);
    if (why == SB_FOR_NAVDATA) {
        j->nav_f = *f;
        j->nav_step = 1;
        j->navset = navset_of(b, f);
    }
    if (why == SB_FOR_GET)
        submit(b, j);
    else
        submit_to(b, &b->reads, j);
    return 0;
}

void sb_lib_read_again(sbox *b, sb_job *j) { submit_to(b, &b->reads, j); }

void sb_lib_upload(sbox *b, sb_client *c, uint32_t id, int kind, const char *name, char *p, size_t n)
{
    sb_job *j = job_new(b, J_CHECK, c);
    size_t i;
    if (j == NULL) {
        free(p);
        c->storing = 0;
        up_line(b, c, id, V2_SBX_R_ERROR, TL(c->lang, server_sweatbox_out_of_memory));
        return;
    }
    j->client = c->id;
    j->id = id;
    j->kind = (uint8_t)kind;
    v2s_strcpy(j->name, sizeof j->name, name);
    j->text = p;
    j->n = j->held = n;
    b->up_bytes += n;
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
            f = sb_lib_find(b, V2_SBX_F_AIRPORT, ss->airport, 0);
        if (f != NULL)
            j->old = *f;
    }
    submit_to(b, &b->reads, j);
}

int sb_lib_save(sbox *b, sb_client *c, const char *name, const sb_sess *ss, char *p, size_t n, char *err, size_t cap)
{
    const sbx_apt *a = sbx_sim_airport(ss->sim);
    sb_job *j = job_new(b, J_WRITE, c);
    if (j == NULL || !is_text(p, n)) {
        free(p);
        sb_job_free(j);
        v2s_strcpy(err, cap, TL(lang_of(c), server_sweatbox_file_save_failed));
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
        for (i = 0; i < SB_ALL_SLOTS && f == NULL; i++)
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
        v2s_strcpy(err, cap, TE(server_sweatbox_log_names_taken));
        return -1;
    }
    buf_init(&out, V2_SBX_FILE_MAX);
    if (sbx_sim_save_with(ss->sim, &out, sb_apt_name, ss) != 0 || out.err) {
        buf_free(&out);
        v2s_strcpy(err, cap, TE(server_sweatbox_log_too_large));
        return -1;
    }
    return sb_lib_save(b, NULL, name, ss, out.p, out.len, err, cap);
}

int sb_lib_remove(sbox *b, sb_client *c, sb_file *f, char *err, size_t cap)
{
    sb_job *j = job_new(b, J_REMOVE, c);
    uint16_t slot = f->slot;
    if (j == NULL) {
        v2s_strcpy(err, cap, TL(c->lang, server_sweatbox_out_of_memory));
        return -1;
    }
    j->client = c->id;
    j->old = *f;
    log_info(SB_BY_FILE(f->kind, TE(server_sweatbox_log_deleted_airport), TE(server_sweatbox_log_deleted_scenario),
                        TE(server_sweatbox_log_deleted_saved), TE(server_sweatbox_log_deleted_navdata)), c->label, f->name);
    file_gone(b, f);
    b->files[slot].used = 2; /* until its rows are empty */
    b->files[slot].slot = slot;
    submit_write(b, j);
    return 0;
}

void sb_lib_config(sbox *b, sb_client *c, const char *key, const char *value)
{
    sb_job *j = job_new(b, J_CONFIG, c);
    if (j == NULL) {
        sb_job_over(b, c->id, TL(c->lang, server_sweatbox_out_of_memory));
        return;
    }
    j->client = c->id;
    v2s_strcpy(j->key, sizeof j->key, key);
    v2s_strcpy(j->value, sizeof j->value, value);
    submit(b, j);
}

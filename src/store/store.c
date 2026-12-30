/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The storage front end: picks a backend, checks arguments, and computes
 * the values that vary (clock, random epochs) so backend writes stay
 * deterministic. See store.h. */
#include "store/store.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/log.h"
#include "core/thread.h"
#include "crypto/crypto.h"
#include "db/db.h"
#include "store/backend.h"
#include "text/server.h"

/* ---- tables ---- */

#define COLS(a) a, sizeof a / sizeof a[0]

static const store_column users_cols[] = {
    {"cid", STORE_INT, 0},        {"password_hash", STORE_TEXT, 0}, {"first_name", STORE_TEXT, 0},
    {"last_name", STORE_TEXT, 0}, {"email", STORE_TEXT, 0},         {"network_rating", STORE_INT, 0},
    {"pilot_rating", STORE_INT, 0}, {"created_at", STORE_INT, 0},   {"updated_at", STORE_INT, 0},
    {"token_epoch", STORE_INT, 0},
};
static const store_column config_cols[] = {{"key", STORE_TEXT, 0}, {"value", STORE_TEXT, 0}};
static const store_column sessions_cols[] = {
    {"id_hash", STORE_BLOB, 0}, {"cid", STORE_INT, 0}, {"csrf", STORE_BLOB, 0}, {"expires_at", STORE_INT, 0}};
static const store_column tokens_cols[] = {
    {"id", STORE_INT, 0},         {"cid", STORE_INT, 0},        {"name", STORE_TEXT, 0},
    {"token_hash", STORE_BLOB, 0}, {"created_at", STORE_INT, 0}, {"expires_at", STORE_INT, 1},
    {"last_used_at", STORE_INT, 1},
};
static const store_column fp_cols[] = {
    {"id", STORE_INT, 0},       {"cid", STORE_INT, 0},  {"session_id", STORE_INT, 0}, {"callsign", STORE_TEXT, 0},
    {"revision", STORE_INT, 0}, {"plan", STORE_TEXT, 0}, {"filed_at", STORE_INT, 0},  {"updated_at", STORE_INT, 0},
    {"active_at", STORE_INT, 0}, {"changed_ms", STORE_INT, 0},
};
static const store_column sectors_cols[] = {
    {"name", STORE_TEXT, 0},       {"owner_cid", STORE_INT, 0},   {"owner_session", STORE_INT, 0},
    {"callsign", STORE_TEXT, 0},   {"claimed_at", STORE_INT, 0},  {"lease_until", STORE_INT, 0},
    {"term", STORE_INT, 0},
};
static const store_column bookings_cols[] = {
    {"id", STORE_INT, 0},        {"cid", STORE_INT, 0},     {"callsign", STORE_TEXT, 0},
    {"starts_at", STORE_INT, 0}, {"ends_at", STORE_INT, 0}, {"created_at", STORE_INT, 0},
};
static const store_column bans_cols[] = {
    {"id", STORE_INT, 0},     {"kind", STORE_TEXT, 0},       {"target", STORE_TEXT, 0},
    {"reason", STORE_TEXT, 0}, {"by_cid", STORE_INT, 0},     {"created_at", STORE_INT, 0},
    {"expires_at", STORE_INT, 0},
};
static const store_column user_blocks_cols[] = {
    {"id", STORE_INT, 0}, {"cid", STORE_INT, 0}, {"blocked_cid", STORE_INT, 0}, {"created_at", STORE_INT, 0},
};
static const store_column audit_cols[] = {
    {"id", STORE_INT, 0},     {"at", STORE_INT, 0},     {"actor_cid", STORE_INT, 0},
    {"action", STORE_TEXT, 0}, {"target", STORE_TEXT, 0}, {"detail", STORE_TEXT, 0},
};

static const store_column user_languages_cols[] = {{"cid", STORE_INT, 0}, {"language", STORE_TEXT, 0}};

const store_table store_tables[] = {
    {"users", COLS(users_cols), "users"},
    {"config", COLS(config_cols), NULL},
    {"web_sessions", COLS(sessions_cols), NULL},
    {"api_tokens", COLS(tokens_cols), "api_tokens"},
    {"flight_plans", COLS(fp_cols), "flight_plans"},
    {"sectors", COLS(sectors_cols), NULL},
    {"bookings", COLS(bookings_cols), "bookings"},
    {"bans", COLS(bans_cols), "bans"},
    {"audit_log", COLS(audit_cols), "audit_log"},
    {"user_blocks", COLS(user_blocks_cols), NULL},
    {"user_languages", COLS(user_languages_cols), NULL},
};
const size_t store_n_tables = sizeof store_tables / sizeof store_tables[0];

/* ---- handing the store over ---- */

enum { GATE_OPEN = 0, GATE_FROZEN, GATE_GONE, GATE_HELD };

struct store_gate {
    mutex_t mu;
    cond_t cv;
    int state;
    unsigned writing; /* writes under way */
};

/* Every write goes through here. */
#define WRITE(s, call) (write_begin(s) != 0 ? -1 : write_end((s), (call)))

static int write_begin(store *s)
{
    struct store_gate *g = s->gate;
    int ok;
    if (g == NULL)
        return 0;
    mutex_lock(&g->mu);
    while (g->state == GATE_FROZEN)
        cond_wait(&g->cv, &g->mu);
    ok = g->state == GATE_OPEN;
    g->writing += (unsigned)ok;
    mutex_unlock(&g->mu);
    return ok ? 0 : -1;
}

static int write_end(store *s, int rc)
{
    struct store_gate *g = s->gate;
    if (g == NULL)
        return rc;
    mutex_lock(&g->mu);
    if (--g->writing == 0)
        cond_broadcast(&g->cv);
    mutex_unlock(&g->mu);
    return rc;
}

int store_freeze_prepare(store *s)
{
    if (s->gate != NULL)
        return 0;
    s->gate = calloc(1, sizeof *s->gate);
    if (s->gate == NULL)
        return -1;
    mutex_init(&s->gate->mu);
    cond_init(&s->gate->cv);
    return 0;
}

int store_freeze(store *s)
{
    struct store_gate *g = s->gate;
    if (g == NULL)
        return -1;
    mutex_lock(&g->mu);
    if (g->state != GATE_OPEN) {
        mutex_unlock(&g->mu);
        return -1;
    }
    g->state = GATE_FROZEN;
    while (g->writing > 0)
        cond_wait(&g->cv, &g->mu);
    mutex_unlock(&g->mu);
    return 0;
}

int store_hold(store *s)
{
    struct store_gate *g = s->gate;
    int ok;
    if (g == NULL)
        return -1;
    mutex_lock(&g->mu);
    ok = g->state == GATE_OPEN;
    if (ok)
        g->state = GATE_HELD;
    mutex_unlock(&g->mu);
    return ok ? 0 : -1;
}

static void unfreeze(store *s, int state)
{
    struct store_gate *g = s->gate;
    if (g == NULL)
        return;
    mutex_lock(&g->mu);
    if (g->state == GATE_FROZEN) {
        g->state = state;
        cond_broadcast(&g->cv);
    }
    mutex_unlock(&g->mu);
}

void store_thaw(store *s) { unfreeze(s, GATE_OPEN); }
void store_moved_away(store *s) { unfreeze(s, GATE_GONE); }

void store_unhold(store *s)
{
    struct store_gate *g = s->gate;
    if (g == NULL)
        return;
    mutex_lock(&g->mu);
    if (g->state == GATE_HELD)
        g->state = GATE_OPEN;
    mutex_unlock(&g->mu);
}

static int gate_state(store *s)
{
    struct store_gate *g = s->gate;
    int state;
    if (g == NULL)
        return GATE_OPEN;
    mutex_lock(&g->mu);
    state = g->state;
    mutex_unlock(&g->mu);
    return state;
}

/* ---- opening ---- */

static int has_prefix(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }

int store_spec_is_pg(const char *spec)
{
    return spec != NULL &&
           (has_prefix(spec, "postgres://") || has_prefix(spec, "postgresql://") || has_prefix(spec, "pg:"));
}

int store_have_pg(void)
{
#ifdef OPENFSD_PG
    return 1;
#else
    return 0;
#endif
}

store *store_open(const char *spec)
{
    store_options o;
    memset(&o, 0, sizeof o);
    o.spec = spec;
    return store_open_ex(&o);
}

store *store_open_ex(const store_options *o)
{
    if (o->spec == NULL || o->spec[0] == '\0') {
        log_error(TE(server_store_log_none_given));
        return NULL;
    }
    if (store_spec_is_pg(o->spec)) {
#ifdef OPENFSD_PG
        return pg_store_open(o);
#else
        log_error(TE(server_store_log_no_postgres));
        return NULL;
#endif
    }
    return sqlite_store_open(o);
}

void store_close(store *s)
{
    struct store_gate *g;
    if (s == NULL)
        return;
    g = s->gate;
    s->ops->close(s);
    if (g != NULL) {
        cond_destroy(&g->cv);
        mutex_destroy(&g->mu);
        free(g);
    }
}

const char *store_backend(const store *s) { return s->ops->name; }

int store_ping(store *s) { return s->ops->ping(s); }

const char *store_unavailable(store *s)
{
    int state = s != NULL ? gate_state(s) : GATE_OPEN;
    if (state == GATE_GONE)
        return TE(server_store_moved_away);
    if (state == GATE_HELD)
        return TE(server_store_held);
    return s && s->ops->unavailable ? s->ops->unavailable(s) : NULL;
}

int store_begin(store *s) { return s->ops->begin(s); }
int store_commit(store *s) { return s->ops->commit(s); }
int store_rollback(store *s) { return s->ops->rollback(s); }

void store_copy_text(char *out, size_t cap, const char *in, size_t n)
{
    if (cap == 0)
        return;
    if (in == NULL)
        n = 0;
    if (n >= cap)
        n = cap - 1;
    if (n)
        memcpy(out, in, n);
    out[n] = '\0';
}

static long long now_unix(void) { return (long long)time(NULL); }

static int fits(const char *s, size_t cap) { return s != NULL && strlen(s) < cap; }

/* ---- accounts ---- */

int store_user_get(store *s, int cid, store_user *out) { return s->ops->user_get(s, cid, out); }

int store_user_create(store *s, store_user *u)
{
    if (u->cid < 0)
        return -1;
    if (u->token_epoch == 0) {
        /* Start at a random nonzero epoch: 0 is what Go-issued tokens carry,
         * and a CID recreated after deletion (first-boot admin, migration)
         * must not accept the old account's unexpired tokens. */
        unsigned char r[4];
        if (crypto_random(r, sizeof r) != 0)
            return -1;
        u->token_epoch = (int)(((uint32_t)r[0] << 24 | (uint32_t)r[1] << 16 | (uint32_t)r[2] << 8 | r[3]) &
                               0x3fffffffu) + 1;
    }
    u->created_at = u->updated_at = now_unix();
    return WRITE(s, s->ops->user_insert(s, u));
}

int store_user_import(store *s, const store_user *u)
{
    store_user copy = *u;
    if (u->cid <= 0)
        return -1;
    return WRITE(s, s->ops->user_insert(s, &copy));
}

int store_user_update(store *s, const store_user *u)
{
    store_user copy = *u;
    copy.updated_at = now_unix();
    return WRITE(s, s->ops->user_update(s, &copy));
}

int store_user_delete(store *s, int cid) { return WRITE(s, s->ops->user_delete(s, cid)); }
int store_user_count(store *s, int *out) { return s->ops->user_count(s, out); }

int store_user_list(store *s, const char *query, int offset, store_user *out, int cap, int *n, int *total)
{
    *n = 0;
    *total = 0;
    if (offset < 0 || cap < 0)
        return -1;
    return s->ops->user_list(s, query ? query : "", offset, out, cap, n, total);
}

/* ---- settings ---- */

int store_config_get(store *s, const char *key, char *out, size_t cap)
{
    if (cap == 0)
        return -1;
    return s->ops->config_get(s, key, out, cap);
}

int store_config_set(store *s, const char *key, const char *value) { return WRITE(s, s->ops->config_set(s, key, value)); }

int store_config_each(store *s, void (*fn)(void *ctx, const char *key, const char *value), void *ctx)
{
    return s->ops->config_each(s, fn, ctx);
}

typedef struct {
    const char *prefix;
    size_t n;
    void (*fn)(void *ctx, const char *key, const char *value);
    void *ctx;
} prefix_filter;

static void prefix_each(void *ctx, const char *key, const char *value)
{
    prefix_filter *f = ctx;
    if (strncmp(key, f->prefix, f->n) == 0)
        f->fn(f->ctx, key, value);
}

int store_config_prefix(store *s, const char *prefix, void (*fn)(void *ctx, const char *key, const char *value),
                        void *ctx)
{
    char hi[256];
    size_t n = strlen(prefix);
    /* hi: the prefix with its last byte below 0xff raised by one (bytes
     * after it dropped); every key with the prefix sorts below it. */
    while (n > 0 && (unsigned char)prefix[n - 1u] == 0xffu)
        n--;
    if (n == 0 || n >= sizeof hi) {
        prefix_filter f;
        f.prefix = prefix;
        f.n = strlen(prefix);
        f.fn = fn;
        f.ctx = ctx;
        return s->ops->config_each(s, prefix_each, &f);
    }
    memcpy(hi, prefix, n);
    hi[n - 1u] = (char)((unsigned char)hi[n - 1u] + 1u);
    hi[n] = '\0';
    return s->ops->config_range(s, prefix, hi, fn, ctx);
}

/* ---- web sessions ---- */

int store_session_create(store *s, const unsigned char id_hash[32], int cid, const unsigned char csrf[32],
                         long long expires_at)
{
    return WRITE(s, s->ops->session_create(s, id_hash, cid, csrf, expires_at));
}

int store_session_get(store *s, const unsigned char id_hash[32], int *cid, unsigned char csrf[32],
                      long long *expires_at)
{
    return s->ops->session_get(s, id_hash, cid, csrf, expires_at);
}

int store_session_delete(store *s, const unsigned char id_hash[32]) { return WRITE(s, s->ops->session_delete(s, id_hash)); }
int store_session_delete_cid(store *s, int cid) { return WRITE(s, s->ops->session_delete_cid(s, cid)); }

int store_session_delete_cid_except(store *s, int cid, const unsigned char keep[32])
{
    static const unsigned char none[32];
    return WRITE(s, s->ops->session_delete_cid_except(s, cid, keep ? keep : none));
}

int store_session_purge(store *s, long long now) { return WRITE(s, s->ops->session_purge(s, now)); }

/* Read here, delete one by one: the replicated store has an operation for each
 * delete already, and members of an older release know no other. */
int store_session_trim(store *s, int cid, int keep)
{
    unsigned char ids[STORE_SESSION_TRIM][32];
    int i, n = 0, rc = s->ops->session_beyond(s, cid, keep, ids, STORE_SESSION_TRIM, &n);
    for (i = 0; rc == 0 && i < n; i++) {
        rc = s->ops->session_delete(s, ids[i]);
        if (rc == STORE_NOT_FOUND)
            rc = 0; /* signed out meanwhile */
    }
    return rc;
}

/* ---- API tokens ---- */

int store_token_create(store *s, int cid, const char *name, const unsigned char hash[32], long long expires_at,
                       long long *id)
{
    long long ignored;
    return WRITE(s, s->ops->token_create(s, cid, name, hash, now_unix(), expires_at > 0 ? expires_at : 0,
                                id ? id : &ignored));
}

int store_token_find(store *s, const unsigned char hash[32], long long now, store_token *out)
{
    return WRITE(s, s->ops->token_find(s, hash, now, out)); /* it notes when the token was used */
}

int store_token_list(store *s, int cid, store_token *out, int cap, int *n)
{
    *n = 0;
    return cap < 0 ? -1 : s->ops->token_list(s, cid, out, cap, n);
}

int store_token_delete(store *s, long long id, int cid) { return WRITE(s, s->ops->token_delete(s, id, cid)); }
int store_token_delete_cid(store *s, int cid) { return WRITE(s, s->ops->token_delete_cid(s, cid)); }
int store_token_purge(store *s, long long now) { return WRITE(s, s->ops->token_purge(s, now)); }
int store_token_count(store *s, int cid, int *out) { return s->ops->token_count(s, cid, out); }

/* ---- flight plans ---- */

/* The key's callsign, upper-cased, into out. 0, or -1 if empty or too long. */
static int fp_key(const char *callsign, char out[STORE_CALLSIGN_MAX])
{
    size_t i;
    if (callsign == NULL || callsign[0] == '\0' || !fits(callsign, STORE_CALLSIGN_MAX))
        return -1;
    for (i = 0; callsign[i]; i++)
        out[i] = callsign[i] >= 'a' && callsign[i] <= 'z' ? (char)(callsign[i] - 32) : callsign[i];
    out[i] = '\0';
    return 0;
}

int store_fp_put(store *s, store_flightplan *fp, long long now)
{
    char k[STORE_CALLSIGN_MAX];
    if (fp->cid <= 0 || fp_key(fp->callsign, k) != 0 || !fits(fp->plan, sizeof fp->plan))
        return -1;
    memcpy(fp->callsign, k, sizeof k);
    if (fp->changed_ms <= 0)
        fp->changed_ms = now * 1000;
    return WRITE(s, s->ops->fp_put(s, fp, now));
}

int store_fp_get(store *s, int cid, const char *callsign, store_flightplan *out)
{
    char k[STORE_CALLSIGN_MAX];
    if (cid <= 0 || fp_key(callsign, k) != 0)
        return -1;
    return s->ops->fp_get(s, cid, k, out);
}

int store_fp_find(store *s, int cid, const char *callsign, long long since, store_flightplan *out)
{
    store_flightplan fp;
    int rc = store_fp_get(s, cid, callsign, &fp);
    if (rc != 0)
        return rc;
    if (fp.active_at < since)
        return STORE_NOT_FOUND;
    *out = fp;
    return 0;
}

int store_fp_list_cid(store *s, int cid, int offset, store_flightplan *out, int cap, int *n)
{
    *n = 0;
    return offset < 0 || cap < 0 ? -1 : s->ops->fp_list_cid(s, cid, offset, out, cap, n);
}

int store_fp_touch(store *s, int cid, const char *callsign, long long session, long long now)
{
    char k[STORE_CALLSIGN_MAX];
    if (cid <= 0 || fp_key(callsign, k) != 0)
        return -1;
    return WRITE(s, s->ops->fp_touch(s, cid, k, session, now));
}

int store_fp_delete(store *s, int cid, const char *callsign)
{
    char k[STORE_CALLSIGN_MAX];
    if (cid <= 0 || fp_key(callsign, k) != 0)
        return -1;
    return WRITE(s, s->ops->fp_delete(s, cid, k));
}

int store_fp_purge(store *s, long long before) { return WRITE(s, s->ops->fp_purge(s, before)); }

/* ---- sectors ---- */

int store_sector_claim(store *s, const store_sector *c, long long now, store_sector *out)
{
    if (!fits(c->name, sizeof c->name) || c->name[0] == '\0' || c->owner_cid <= 0 ||
        !fits(c->callsign, sizeof c->callsign) || c->lease_until <= now)
        return -1;
    return WRITE(s, s->ops->sector_claim(s, c, now, out));
}

int store_sector_release(store *s, const char *name, long long session)
{
    return WRITE(s, s->ops->sector_release(s, name, session));
}

int store_sector_get(store *s, const char *name, store_sector *out) { return s->ops->sector_get(s, name, out); }

int store_sector_list(store *s, store_sector *out, int cap, int *n)
{
    *n = 0;
    return cap < 0 ? -1 : s->ops->sector_list(s, out, cap, n);
}

/* ---- bookings ---- */

int store_booking_create(store *s, store_booking *b)
{
    if (b->cid <= 0 || b->ends_at <= b->starts_at || !fits(b->callsign, sizeof b->callsign) ||
        b->callsign[0] == '\0')
        return -1;
    return WRITE(s, s->ops->booking_create(s, b));
}

int store_booking_delete(store *s, long long id, int cid) { return WRITE(s, s->ops->booking_delete(s, id, cid)); }

int store_booking_list(store *s, long long from, long long to, store_booking *out, int cap, int *n)
{
    *n = 0;
    return cap < 0 ? -1 : s->ops->booking_list(s, from, to, out, cap, n);
}

/* ---- bans ---- */

int store_ban_add(store *s, store_ban *b)
{
    if (!fits(b->kind, sizeof b->kind) || !fits(b->target, sizeof b->target) ||
        !fits(b->reason, sizeof b->reason) || b->target[0] == '\0' ||
        (strcmp(b->kind, "cid") != 0 && strcmp(b->kind, "ip") != 0))
        return -1;
    return WRITE(s, s->ops->ban_add(s, b));
}

int store_ban_lift(store *s, long long id) { return WRITE(s, s->ops->ban_lift(s, id)); }

int store_ban_find(store *s, const char *kind, const char *target, long long now, store_ban *out)
{
    return s->ops->ban_find(s, kind, target, now, out);
}

/* ---- user blocks ---- */

int store_block_set(store *s, int cid, int blocked_cid, int on, long long now)
{
    if (cid <= 0 || blocked_cid <= 0 || cid == blocked_cid)
        return -1;
    return WRITE(s, s->ops->block_set(s, cid, blocked_cid, on != 0, now));
}

int store_block_list(store *s, int cid, int *out, int cap, int *n)
{
    *n = 0;
    return cap < 0 ? -1 : s->ops->block_list(s, cid, out, cap, n);
}

/* ---- languages ---- */

int store_language_set(store *s, int cid, const char *tag)
{
    size_t i;
    if (cid <= 0)
        return -1;
    for (i = 0; tag[i]; i++) {
        char c = tag[i];
        if (i + 1 >= STORE_LANGUAGE_MAX ||
            !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-'))
            return -1;
    }
    return WRITE(s, s->ops->language_set(s, cid, tag));
}

int store_language_get(store *s, int cid, char *out, size_t cap)
{
    if (cap == 0)
        return -1;
    out[0] = '\0';
    return s->ops->language_get(s, cid, out, cap);
}

int store_ban_list(store *s, int offset, store_ban *out, int cap, int *n, int *total)
{
    *n = 0;
    *total = 0;
    return offset < 0 || cap < 0 ? -1 : s->ops->ban_list(s, offset, out, cap, n, total);
}

/* ---- audit ---- */

int store_audit_append(store *s, store_audit *a)
{
    if (!fits(a->action, sizeof a->action) || a->action[0] == '\0' || !fits(a->target, sizeof a->target) ||
        !fits(a->detail, sizeof a->detail))
        return -1;
    return WRITE(s, s->ops->audit_append(s, a));
}

int store_audit_list(store *s, long long before_id, store_audit *out, int cap, int *n)
{
    *n = 0;
    return cap < 0 ? -1 : s->ops->audit_list(s, before_id, out, cap, n);
}

/* ---- whole tables ---- */

int store_dump(store *s, const store_table *t, int (*fn)(void *ctx, const store_value *row), void *ctx)
{
    return s->ops->dump(s, t, fn, ctx);
}

int store_load(store *s, const store_table *t, const store_value *row) { return WRITE(s, s->ops->load(s, t, row)); }

typedef struct {
    sha256_ctx h;
    const store_table *t;
    long long rows;
} digest_ctx;

static void put_be64(sha256_ctx *h, unsigned long long v)
{
    unsigned char b[8];
    int i;
    for (i = 7; i >= 0; i--) {
        b[i] = (unsigned char)(v & 0xff);
        v >>= 8;
    }
    sha256_update(h, b, sizeof b);
}

static int digest_row(void *ctx, const store_value *row)
{
    digest_ctx *d = ctx;
    size_t i;
    for (i = 0; i < d->t->n_cols; i++) {
        unsigned char tag = row[i].null ? 0 : d->t->cols[i].type == STORE_INT ? 1 : 2;
        sha256_update(&d->h, &tag, 1);
        if (tag == 1) {
            put_be64(&d->h, (unsigned long long)row[i].i);
        } else if (tag == 2) {
            put_be64(&d->h, (unsigned long long)row[i].n);
            if (row[i].n)
                sha256_update(&d->h, row[i].p, row[i].n);
        }
    }
    d->rows++;
    return 0;
}

int store_digest(store *s, const store_table *t, unsigned char out[32], long long *rows)
{
    digest_ctx d;
    int rc;
    sha256_init(&d.h);
    d.t = t;
    d.rows = 0;
    sha256_update(&d.h, t->name, strlen(t->name));
    rc = store_dump(s, t, digest_row, &d);
    sha256_final(&d.h, out);
    *rows = d.rows;
    return rc;
}

const store_table *store_table_named(const char *name)
{
    size_t i;
    for (i = 0; i < store_n_tables; i++)
        if (strcmp(store_tables[i].name, name) == 0)
            return &store_tables[i];
    return NULL;
}

typedef struct {
    store *dst;
    const store_table *t;
    long long rows;
} copy_ctx;

static int copy_row(void *ctx, const store_value *row)
{
    copy_ctx *c = ctx;
    if (store_load(c->dst, c->t, row) != 0) {
        log_error(TE(server_store_log_copy_failed), c->t->name);
        return -1;
    }
    c->rows++;
    return 0;
}

int store_copy(store *src, store *dst, long long *rows)
{
    size_t i;
    if (store_begin(src) != 0)
        return -1;
    if (store_begin(dst) != 0) {
        store_rollback(src);
        return -1;
    }
    for (i = 0; i < store_n_tables; i++) {
        copy_ctx c;
        c.dst = dst;
        c.t = &store_tables[i];
        c.rows = 0;
        if (store_dump(src, c.t, copy_row, &c) != 0) {
            store_rollback(dst);
            store_rollback(src);
            return -1;
        }
        if (rows)
            rows[i] = c.rows;
    }
    if (store_commit(dst) != 0) {
        store_rollback(dst);
        store_rollback(src);
        return -1;
    }
    store_rollback(src); /* end the read snapshot */
    return 0;
}

int store_compare(store *a, store *b, size_t *which)
{
    size_t i;
    for (i = 0; i < store_n_tables; i++) {
        unsigned char ha[32], hb[32];
        long long ra, rb;
        if (store_digest(a, &store_tables[i], ha, &ra) != 0 || store_digest(b, &store_tables[i], hb, &rb) != 0)
            return -1;
        if (ra != rb || memcmp(ha, hb, 32) != 0) {
            if (which)
                *which = i;
            return 1;
        }
    }
    return 0;
}

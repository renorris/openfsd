/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Replicated store state machine. See rsm.h and docs/clustering.md. */
#include "cluster/rsm.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/compat.h"
#include "core/log.h"
#include "core/thread.h"
#include "crypto/aead.h"
#include "db/backup.h"
#include "db/db.h"
#include "store/backend.h"

#define SNAP_MAGIC "ORSMSNAP"
#define SNAP_VERSION 1u

typedef struct {
    uint64_t seq;
    uint32_t len;
    unsigned char *res;
} dd_ent;

typedef struct {
    uint64_t origin;
    uint64_t last_index;
    uint32_t head, count;
    dd_ent ring[RSM_DEDUP];
} dd_origin;

struct rsm {
    store *db;
    rsm_hooks hooks;
    mutex_t mu; /* guards the fields below that other threads read */
    uint64_t applied, chain, meta_version;
    rsm_member members[RSM_MAX_MEMBERS];
    size_t n_members;
    rsm_key keys[RSM_MAX_KEYS];
    size_t n_keys;
    uint64_t snaps_saved, snaps_restored;
    int level, compat, compat_min;
    int halted;
    char halt_why[200];
    /* group thread only */
    dd_origin *origins[RSM_MAX_ORIGINS];
    size_t n_origins;
};

/* ---- encoding ---- */

void rsm_put_u8(buf *b, unsigned v)
{
    unsigned char c = (unsigned char)(v & 0xffu);
    buf_put(b, &c, 1);
}

void rsm_put_u32(buf *b, uint32_t v)
{
    unsigned char t[4];
    int i;
    for (i = 0; i < 4; i++)
        t[i] = (unsigned char)((v >> (8 * i)) & 0xffu);
    buf_put(b, t, 4);
}

void rsm_put_u64(buf *b, uint64_t v)
{
    unsigned char t[8];
    int i;
    for (i = 0; i < 8; i++)
        t[i] = (unsigned char)((v >> (8 * i)) & 0xffu);
    buf_put(b, t, 8);
}

void rsm_put_i64(buf *b, long long v) { rsm_put_u64(b, (uint64_t)v); }

void rsm_put_bytes(buf *b, const void *p, size_t n)
{
    if (n > 0xffffffffu) {
        b->err = 1;
        return;
    }
    rsm_put_u32(b, (uint32_t)n);
    if (n)
        buf_put(b, p, n);
}

void rsm_put_str(buf *b, const char *s) { rsm_put_bytes(b, s ? s : "", s ? strlen(s) : 0); }

void rsm_put_raw(buf *b, const void *p, size_t n) { buf_put(b, p, n); }

void rsm_op_begin(buf *b, int op)
{
    rsm_put_u8(b, RSM_VERSION);
    rsm_put_u8(b, (unsigned)op);
    rsm_put_u64(b, 0);
    rsm_put_u64(b, 0);
}

static void put_at(unsigned char *p, uint64_t v)
{
    int i;
    for (i = 0; i < 8; i++)
        p[i] = (unsigned char)((v >> (8 * i)) & 0xffu);
}

void rsm_op_set_id(buf *b, uint64_t origin, uint64_t seq)
{
    if (b->len < RSM_HDR)
        return;
    put_at((unsigned char *)b->p + 2, origin);
    put_at((unsigned char *)b->p + 10, seq);
}

int rsm_op_code(const unsigned char *p, size_t n)
{
    if (n < RSM_HDR || p[0] != RSM_VERSION)
        return -1;
    return p[1];
}

void rsm_rd_init(rsm_rd *r, const void *p, size_t n)
{
    r->p = p;
    r->n = p ? n : 0;
    r->off = 0;
    r->err = 0;
}

static const unsigned char *take(rsm_rd *r, size_t k)
{
    const unsigned char *q;
    if (r->err || r->n - r->off < k) {
        r->err = 1;
        return NULL;
    }
    q = r->p + r->off;
    r->off += k;
    return q;
}

unsigned rsm_get_u8(rsm_rd *r)
{
    const unsigned char *q = take(r, 1);
    return q ? q[0] : 0;
}

uint32_t rsm_get_u32(rsm_rd *r)
{
    const unsigned char *q = take(r, 4);
    uint32_t v = 0;
    int i;
    if (q == NULL)
        return 0;
    for (i = 0; i < 4; i++)
        v |= (uint32_t)q[i] << (8 * i);
    return v;
}

uint64_t rsm_get_u64(rsm_rd *r)
{
    const unsigned char *q = take(r, 8);
    uint64_t v = 0;
    int i;
    if (q == NULL)
        return 0;
    for (i = 0; i < 8; i++)
        v |= (uint64_t)q[i] << (8 * i);
    return v;
}

long long rsm_get_i64(rsm_rd *r) { return (long long)rsm_get_u64(r); }

const unsigned char *rsm_get_bytes(rsm_rd *r, size_t *len)
{
    uint32_t n = rsm_get_u32(r);
    const unsigned char *q = take(r, n);
    *len = q ? n : 0;
    return q;
}

void rsm_get_str(rsm_rd *r, char *out, size_t cap)
{
    size_t n;
    const unsigned char *q = rsm_get_bytes(r, &n);
    if (cap == 0)
        return;
    if (q == NULL || n >= cap) {
        if (q != NULL)
            r->err = 1;
        out[0] = '\0';
        return;
    }
    if (n)
        memcpy(out, q, n);
    out[n] = '\0';
}

void rsm_get_raw(rsm_rd *r, void *out, size_t n)
{
    const unsigned char *q = take(r, n);
    if (q)
        memcpy(out, q, n);
    else
        memset(out, 0, n);
}

int rsm_result_rc(rsm_rd *r, const void *p, size_t n)
{
    long long rc;
    rsm_rd_init(r, p, n);
    rc = rsm_get_i64(r);
    if (r->err || rc < -1 || rc > 3)
        return -1;
    return (int)rc;
}

/* ---- shared record encoders and row codecs ---- */

void rsm_enc_user(buf *b, int op, const store_user *u)
{
    rsm_op_begin(b, op);
    rsm_put_i64(b, u->cid);
    rsm_put_str(b, u->password_hash);
    rsm_put_str(b, u->first_name);
    rsm_put_str(b, u->last_name);
    rsm_put_str(b, u->email);
    rsm_put_i64(b, u->network_rating);
    rsm_put_i64(b, u->pilot_rating);
    rsm_put_i64(b, u->token_epoch);
    rsm_put_i64(b, u->created_at);
    rsm_put_i64(b, u->updated_at);
}

static void dec_user(rsm_rd *r, store_user *u)
{
    memset(u, 0, sizeof *u);
    u->cid = (int)rsm_get_i64(r);
    rsm_get_str(r, u->password_hash, sizeof u->password_hash);
    rsm_get_str(r, u->first_name, sizeof u->first_name);
    rsm_get_str(r, u->last_name, sizeof u->last_name);
    rsm_get_str(r, u->email, sizeof u->email);
    u->network_rating = (int)rsm_get_i64(r);
    u->pilot_rating = (int)rsm_get_i64(r);
    u->token_epoch = (int)rsm_get_i64(r);
    u->created_at = rsm_get_i64(r);
    u->updated_at = rsm_get_i64(r);
}

static void put_sector(buf *b, const store_sector *x)
{
    rsm_put_str(b, x->name);
    rsm_put_i64(b, x->owner_cid);
    rsm_put_i64(b, x->owner_session);
    rsm_put_str(b, x->callsign);
    rsm_put_i64(b, x->claimed_at);
    rsm_put_i64(b, x->lease_until);
    rsm_put_i64(b, x->term);
}

void rsm_dec_sector(rsm_rd *r, store_sector *x)
{
    memset(x, 0, sizeof *x);
    rsm_get_str(r, x->name, sizeof x->name);
    x->owner_cid = (int)rsm_get_i64(r);
    x->owner_session = rsm_get_i64(r);
    rsm_get_str(r, x->callsign, sizeof x->callsign);
    x->claimed_at = rsm_get_i64(r);
    x->lease_until = rsm_get_i64(r);
    x->term = rsm_get_i64(r);
}

void rsm_enc_sector_claim(buf *b, const store_sector *c, long long now)
{
    rsm_op_begin(b, RSM_SECTOR_CLAIM);
    put_sector(b, c);
    rsm_put_i64(b, now);
}

void rsm_enc_sector_release(buf *b, const char *name, long long session)
{
    rsm_op_begin(b, RSM_SECTOR_RELEASE);
    rsm_put_str(b, name);
    rsm_put_i64(b, session);
}

void rsm_enc_config_set(buf *b, const char *key, const char *value)
{
    rsm_op_begin(b, RSM_CONFIG_SET);
    rsm_put_str(b, key);
    rsm_put_str(b, value);
}

void rsm_enc_audit(buf *b, const store_audit *a)
{
    rsm_op_begin(b, RSM_AUDIT_APPEND);
    rsm_put_i64(b, a->id);
    rsm_put_i64(b, a->at);
    rsm_put_i64(b, a->actor_cid);
    rsm_put_str(b, a->action);
    rsm_put_str(b, a->target);
    rsm_put_str(b, a->detail);
}

void rsm_enc_members(buf *b, const rsm_member *m, size_t n)
{
    size_t i;
    rsm_op_begin(b, RSM_MEMBER_SET);
    rsm_put_u32(b, (uint32_t)n);
    for (i = 0; i < n; i++) {
        rsm_put_u64(b, m[i].id);
        rsm_put_u8(b, m[i].role);
        rsm_put_str(b, m[i].addr);
        rsm_put_raw(b, m[i].pub, 32);
    }
}

static void put_token(buf *b, const store_token *t)
{
    rsm_put_i64(b, t->id);
    rsm_put_i64(b, t->cid);
    rsm_put_str(b, t->name);
    rsm_put_i64(b, t->created_at);
    rsm_put_i64(b, t->expires_at);
    rsm_put_i64(b, t->last_used_at);
}

void rsm_dec_token(rsm_rd *r, store_token *t)
{
    memset(t, 0, sizeof *t);
    t->id = rsm_get_i64(r);
    t->cid = (int)rsm_get_i64(r);
    rsm_get_str(r, t->name, sizeof t->name);
    t->created_at = rsm_get_i64(r);
    t->expires_at = rsm_get_i64(r);
    t->last_used_at = rsm_get_i64(r);
}

static void put_fp(buf *b, const store_flightplan *f)
{
    rsm_put_i64(b, f->id);
    rsm_put_i64(b, f->cid);
    rsm_put_i64(b, f->session_id);
    rsm_put_str(b, f->callsign);
    rsm_put_i64(b, f->revision);
    rsm_put_str(b, f->plan);
    rsm_put_i64(b, f->filed_at);
    rsm_put_i64(b, f->updated_at);
    rsm_put_i64(b, f->active_at);
    rsm_put_i64(b, f->changed_ms);
}

/* The plan in an RSM_FP_PUT record (no active_at: the store sets it; its
 * changed_ms follows the record's time). */
static void dec_fp_record(rsm_rd *r, store_flightplan *f)
{
    memset(f, 0, sizeof *f);
    f->id = rsm_get_i64(r);
    f->cid = (int)rsm_get_i64(r);
    f->session_id = rsm_get_i64(r);
    rsm_get_str(r, f->callsign, sizeof f->callsign);
    f->revision = (int)rsm_get_i64(r);
    rsm_get_str(r, f->plan, sizeof f->plan);
    f->filed_at = rsm_get_i64(r);
    f->updated_at = rsm_get_i64(r);
}

void rsm_dec_fp(rsm_rd *r, store_flightplan *f)
{
    dec_fp_record(r, f);
    f->active_at = rsm_get_i64(r);
    f->changed_ms = rsm_get_i64(r);
}

/* ---- opening ---- */

static void remove_db_files(const char *path)
{
    static const char *const sfx[] = {"", "-wal", "-shm", "-journal"};
    char p[1100];
    size_t i;
    if (strcmp(path, ":memory:") == 0 || strlen(path) > 1000)
        return;
    for (i = 0; i < sizeof sfx / sizeof sfx[0]; i++) {
        snprintf(p, sizeof p, "%s%s", path, sfx[i]);
        (void)remove(p);
    }
}

rsm *rsm_open(const char *path, const rsm_hooks *hooks)
{
    rsm *m;
    store_options o;
    if (path == NULL || strlen(path) > 1000)
        return NULL;
    m = calloc(1, sizeof *m);
    if (m == NULL)
        return NULL;
    if (hooks)
        m->hooks = *hooks;
    remove_db_files(path);
    memset(&o, 0, sizeof o);
    o.spec = path;
    /* Rebuilt from the snapshot and the log: start at the first level's
     * schema; a snapshot or RSM_LEVEL_SET records move it on. */
    o.schema = db_schema_for_level(1);
    m->level = 1;
    m->compat = OPENFSD_COMPAT;
    m->compat_min = OPENFSD_COMPAT_MIN;
    m->db = sqlite_store_open(&o);
    if (m->db == NULL) {
        free(m);
        return NULL;
    }
    (void)db_replica_mode(m->db);
    mutex_init(&m->mu);
    return m;
}

static void dd_free(rsm *m)
{
    size_t i, k;
    for (i = 0; i < m->n_origins; i++) {
        for (k = 0; k < RSM_DEDUP; k++)
            free(m->origins[i]->ring[k].res);
        free(m->origins[i]);
        m->origins[i] = NULL;
    }
    m->n_origins = 0;
}

void rsm_close(rsm *m)
{
    if (m == NULL)
        return;
    store_close(m->db);
    dd_free(m);
    mutex_destroy(&m->mu);
    free(m);
}

store *rsm_local(rsm *m) { return m->db; }

uint64_t rsm_applied(rsm *m)
{
    uint64_t v;
    mutex_lock(&m->mu);
    v = m->applied;
    mutex_unlock(&m->mu);
    return v;
}

uint64_t rsm_chain(rsm *m)
{
    uint64_t v;
    mutex_lock(&m->mu);
    v = m->chain;
    mutex_unlock(&m->mu);
    return v;
}

uint64_t rsm_meta_version(rsm *m)
{
    uint64_t v;
    mutex_lock(&m->mu);
    v = m->meta_version;
    mutex_unlock(&m->mu);
    return v;
}

size_t rsm_members(rsm *m, rsm_member *out, size_t cap)
{
    size_t n;
    mutex_lock(&m->mu);
    n = m->n_members < cap ? m->n_members : cap;
    if (n)
        memcpy(out, m->members, n * sizeof *out);
    mutex_unlock(&m->mu);
    return n;
}

size_t rsm_keys(rsm *m, rsm_key *out, size_t cap)
{
    size_t n;
    mutex_lock(&m->mu);
    n = m->n_keys < cap ? m->n_keys : cap;
    if (n)
        memcpy(out, m->keys, n * sizeof *out);
    mutex_unlock(&m->mu);
    return n;
}

void rsm_snap_counts(rsm *m, uint64_t *saved, uint64_t *restored)
{
    mutex_lock(&m->mu);
    *saved = m->snaps_saved;
    *restored = m->snaps_restored;
    mutex_unlock(&m->mu);
}

/* ---- dedup of retried writes ---- */

static dd_origin *dd_find(rsm *m, uint64_t origin)
{
    size_t i;
    for (i = 0; i < m->n_origins; i++)
        if (m->origins[i]->origin == origin)
            return m->origins[i];
    return NULL;
}

static const dd_ent *dd_lookup(rsm *m, uint64_t origin, uint64_t seq)
{
    dd_origin *o = dd_find(m, origin);
    uint32_t k;
    if (o == NULL)
        return NULL;
    for (k = 0; k < o->count; k++) {
        const dd_ent *e = &o->ring[(o->head + RSM_DEDUP - 1 - k) % RSM_DEDUP];
        if (e->seq == seq)
            return e;
    }
    return NULL;
}

static dd_origin *dd_origin_get(rsm *m, uint64_t origin)
{
    dd_origin *o = dd_find(m, origin);
    size_t i, victim = 0;
    if (o)
        return o;
    if (m->n_origins == RSM_MAX_ORIGINS) {
        /* Forget the proposer that wrote least recently (deterministic). */
        for (i = 1; i < m->n_origins; i++)
            if (m->origins[i]->last_index < m->origins[victim]->last_index)
                victim = i;
        o = m->origins[victim];
        for (i = 0; i < RSM_DEDUP; i++)
            free(o->ring[i].res);
        memset(o, 0, sizeof *o);
    } else {
        o = calloc(1, sizeof *o);
        if (o == NULL)
            return NULL;
        m->origins[m->n_origins++] = o;
    }
    o->origin = origin;
    return o;
}

/* 0 ok, -1 out of memory: the node must stop (it would diverge). */
static int dd_record(rsm *m, uint64_t origin, uint64_t seq, uint64_t index, const void *res, size_t len)
{
    dd_origin *o = dd_origin_get(m, origin);
    dd_ent *e;
    unsigned char *copy;
    if (o == NULL)
        return -1;
    copy = malloc(len ? len : 1);
    if (copy == NULL)
        return -1;
    if (len)
        memcpy(copy, res, len);
    e = &o->ring[o->head];
    free(e->res);
    e->seq = seq;
    e->len = (uint32_t)len;
    e->res = copy;
    o->head = (o->head + 1) % RSM_DEDUP;
    if (o->count < RSM_DEDUP)
        o->count++;
    o->last_index = index;
    return 0;
}

/* ---- apply ---- */

static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
    const unsigned char *q = p;
    size_t i;
    for (i = 0; i < n; i++)
        h = (h ^ q[i]) * 0x100000001b3ull;
    return h;
}

static void res_rc(buf *out, int rc) { rsm_put_i64(out, rc); }

/* Stop applying (rsm_halted): log why once. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
static void halt(rsm *m, const char *fmt, ...)
{
    va_list ap;
    mutex_lock(&m->mu);
    if (!m->halted) {
        va_start(ap, fmt);
        vsnprintf(m->halt_why, sizeof m->halt_why, fmt, ap);
        va_end(ap);
        m->halted = 1;
        log_error("cluster: %s", m->halt_why);
    }
    mutex_unlock(&m->mu);
}

/* The schema of a level. A level above this binary's newest is reached
 * only by a test member that claims it: the newest schema. */
static int schema_at(int level)
{
    return level > OPENFSD_COMPAT ? DB_SCHEMA_VERSION : db_schema_for_level(level);
}

static int find_member(const rsm *m, uint64_t id)
{
    size_t i;
    for (i = 0; i < m->n_members; i++)
        if (m->members[i].id == id)
            return (int)i;
    return -1;
}

static int apply_meta(rsm *m, int op, rsm_rd *r)
{
    int rc = 0;
    mutex_lock(&m->mu);
    if (op == RSM_MEMBER_SET) {
        uint32_t n = rsm_get_u32(r), i;
        rsm_member *xs = n <= RSM_MAX_MEMBERS ? calloc(n ? n : 1, sizeof *xs) : NULL;
        if (xs == NULL) {
            rc = -1;
        } else {
            for (i = 0; i < n; i++) {
                xs[i].id = rsm_get_u64(r);
                xs[i].role = (uint8_t)rsm_get_u8(r);
                rsm_get_str(r, xs[i].addr, sizeof xs[i].addr);
                rsm_get_raw(r, xs[i].pub, sizeof xs[i].pub);
                if (xs[i].id == 0 || xs[i].role < RSM_ROLE_VOTER || xs[i].role > RSM_ROLE_SPARE)
                    r->err = 1;
            }
            if (r->err)
                rc = -1;
            for (i = 0; i < n && rc == 0; i++) {
                int at = find_member(m, xs[i].id);
                if (at >= 0) {
                    m->members[at] = xs[i];
                } else if (m->n_members == RSM_MAX_MEMBERS) {
                    rc = STORE_CONFLICT;
                } else {
                    /* sorted by id */
                    size_t k = m->n_members;
                    while (k > 0 && m->members[k - 1].id > xs[i].id) {
                        m->members[k] = m->members[k - 1];
                        k--;
                    }
                    m->members[k] = xs[i];
                    m->n_members++;
                }
            }
            free(xs);
        }
    } else if (op == RSM_MEMBER_DEL) {
        uint64_t id = rsm_get_u64(r);
        int at = find_member(m, id);
        if (r->err)
            rc = -1;
        else if (at < 0)
            rc = STORE_NOT_FOUND;
        else {
            memmove(&m->members[at], &m->members[at + 1], (m->n_members - (size_t)at - 1) * sizeof m->members[0]);
            m->n_members--;
        }
    } else if (op == RSM_MEMBER_REPLACE) {
        uint64_t dead = rsm_get_u64(r), spare = rsm_get_u64(r);
        int d = find_member(m, dead), sp = find_member(m, spare);
        if (r->err || dead == spare)
            rc = -1;
        else if (d < 0 || sp < 0)
            rc = STORE_NOT_FOUND;
        else if (m->members[sp].role != RSM_ROLE_SPARE || m->members[d].role == RSM_ROLE_SPARE)
            rc = STORE_CONFLICT;
        else {
            m->members[sp].role = RSM_ROLE_VOTER;
            if (m->members[d].role == RSM_ROLE_WITNESS) {
                memmove(&m->members[d], &m->members[d + 1], (m->n_members - (size_t)d - 1) * sizeof m->members[0]);
                m->n_members--;
            } else {
                m->members[d].role = RSM_ROLE_SPARE;
            }
        }
    } else if (op == RSM_KEY_ADD) {
        rsm_key k;
        k.created = rsm_get_i64(r);
        rsm_get_raw(r, k.key, sizeof k.key);
        if (r->err) {
            rc = -1;
        } else {
            k.id = m->n_keys ? m->keys[0].id + 1 : 1;
            memmove(&m->keys[1], &m->keys[0], (RSM_MAX_KEYS - 1) * sizeof m->keys[0]);
            m->keys[0] = k;
            if (m->n_keys < RSM_MAX_KEYS)
                m->n_keys++;
        }
    }
    if (rc == 0)
        m->meta_version++;
    mutex_unlock(&m->mu);
    return rc;
}

void rsm_keys_order(rsm_key *k, size_t n, long long now_s)
{
    rsm_key sign;
    size_t i;
    if (n < 2)
        return;
    for (i = 0; i + 1 < n && k[i].created > now_s - RSM_KEY_SETTLE_S; i++)
        ;
    sign = k[i];
    memmove(&k[1], &k[0], i * sizeof *k);
    k[0] = sign;
    crypto_wipe_mem(&sign, sizeof sign);
}

static int apply_load(rsm *m, rsm_rd *r)
{
    char name[64];
    const store_table *t;
    store_value row[16];
    uint32_t n, i;
    rsm_get_str(r, name, sizeof name);
    n = rsm_get_u32(r);
    t = store_table_named(name);
    if (r->err || t == NULL || n != t->n_cols || n > 16)
        return -1;
    memset(row, 0, sizeof row);
    for (i = 0; i < n; i++) {
        row[i].null = (int)rsm_get_u8(r);
        if (row[i].null)
            continue;
        if (t->cols[i].type == STORE_INT) {
            row[i].i = rsm_get_i64(r);
        } else {
            size_t len;
            row[i].p = (const char *)rsm_get_bytes(r, &len);
            row[i].n = len;
        }
    }
    if (r->err)
        return -1;
    return m->db->ops->load(m->db, t, row);
}

/* Run one store write; the result payload follows the return code. */
static void apply_store(rsm *m, int op, rsm_rd *r, buf *out)
{
    store *d = m->db;
    const store_ops *o = d->ops;
    int rc = -1;
    unsigned char h1[32], h2[32];
    char key[256], name[STORE_NAME_MAX];
    switch (op) {
    case RSM_USER_INSERT: {
        store_user u;
        dec_user(r, &u);
        if (r->err)
            break;
        rc = o->user_insert(d, &u);
        res_rc(out, rc);
        rsm_put_i64(out, u.cid);
        return;
    }
    case RSM_USER_UPDATE: {
        store_user u;
        dec_user(r, &u);
        if (!r->err)
            rc = o->user_update(d, &u);
        break;
    }
    case RSM_USER_DELETE: {
        int cid = (int)rsm_get_i64(r);
        if (!r->err)
            rc = o->user_delete(d, cid);
        break;
    }
    case RSM_CONFIG_SET: {
        char value[8192];
        rsm_get_str(r, key, sizeof key);
        rsm_get_str(r, value, sizeof value);
        if (!r->err)
            rc = o->config_set(d, key, value);
        if (rc == 0 && m->hooks.on_config)
            m->hooks.on_config(m->hooks.ctx, key);
        break;
    }
    case RSM_SESSION_CREATE: {
        long long cid, exp;
        rsm_get_raw(r, h1, 32);
        cid = rsm_get_i64(r);
        rsm_get_raw(r, h2, 32);
        exp = rsm_get_i64(r);
        if (!r->err)
            rc = o->session_create(d, h1, (int)cid, h2, exp);
        break;
    }
    case RSM_SESSION_DELETE:
        rsm_get_raw(r, h1, 32);
        if (!r->err)
            rc = o->session_delete(d, h1);
        break;
    case RSM_SESSION_DELETE_CID: {
        long long cid = rsm_get_i64(r);
        if (!r->err)
            rc = o->session_delete_cid(d, (int)cid);
        break;
    }
    case RSM_SESSION_DELETE_CID_EXCEPT: {
        long long cid = rsm_get_i64(r);
        rsm_get_raw(r, h1, 32);
        if (!r->err)
            rc = o->session_delete_cid_except(d, (int)cid, h1);
        break;
    }
    case RSM_SESSION_PURGE: {
        long long now = rsm_get_i64(r);
        if (!r->err)
            rc = o->session_purge(d, now);
        break;
    }
    case RSM_TOKEN_CREATE: {
        long long cid, created, exp, id = 0;
        cid = rsm_get_i64(r);
        rsm_get_str(r, name, sizeof name);
        rsm_get_raw(r, h1, 32);
        created = rsm_get_i64(r);
        exp = rsm_get_i64(r);
        if (!r->err)
            rc = o->token_create(d, (int)cid, name, h1, created, exp, &id);
        res_rc(out, rc);
        rsm_put_i64(out, id);
        return;
    }
    case RSM_TOKEN_FIND: {
        store_token t;
        long long now;
        memset(&t, 0, sizeof t);
        rsm_get_raw(r, h1, 32);
        now = rsm_get_i64(r);
        if (!r->err)
            rc = o->token_find(d, h1, now, &t);
        res_rc(out, rc);
        put_token(out, &t);
        return;
    }
    case RSM_TOKEN_DELETE: {
        long long id = rsm_get_i64(r), cid = rsm_get_i64(r);
        if (!r->err)
            rc = o->token_delete(d, id, (int)cid);
        break;
    }
    case RSM_TOKEN_DELETE_CID: {
        long long cid = rsm_get_i64(r);
        if (!r->err)
            rc = o->token_delete_cid(d, (int)cid);
        break;
    }
    case RSM_TOKEN_PURGE: {
        long long now = rsm_get_i64(r);
        if (!r->err)
            rc = o->token_purge(d, now);
        break;
    }
    case RSM_FP_PUT: {
        store_flightplan f;
        long long now;
        char k[STORE_CALLSIGN_MAX];
        size_t i;
        dec_fp_record(r, &f);
        now = rsm_get_i64(r);
        /* Records written before plan writes were ordered have no change
         * time: the write's own time stands in. */
        f.changed_ms = !r->err && r->off < r->n ? rsm_get_i64(r) : 0;
        if (f.changed_ms <= 0)
            f.changed_ms = now * 1000;
        /* Records written before schema 6 may carry a lower-case callsign:
         * the key is upper-cased, as the front end does. */
        for (i = 0; f.callsign[i]; i++)
            k[i] = f.callsign[i] >= 'a' && f.callsign[i] <= 'z' ? (char)(f.callsign[i] - 32) : f.callsign[i];
        k[i] = '\0';
        memcpy(f.callsign, k, i + 1u);
        if (!r->err)
            rc = f.cid > 0 && f.callsign[0] ? o->fp_put(d, &f, now) : -1;
        res_rc(out, rc);
        put_fp(out, &f);
        return;
    }
    case RSM_FP_DELETE:
        (void)rsm_get_i64(r); /* a session: nothing is kept by session any more */
        rc = 0;
        break;
    case RSM_FP_PURGE: {
        long long before = rsm_get_i64(r);
        if (!r->err)
            rc = o->fp_purge(d, before);
        break;
    }
    case RSM_FP_TOUCH: {
        char cs[STORE_CALLSIGN_MAX];
        long long cid = rsm_get_i64(r), session, now;
        rsm_get_str(r, cs, sizeof cs);
        session = rsm_get_i64(r);
        now = rsm_get_i64(r);
        if (!r->err)
            rc = o->fp_touch(d, (int)cid, cs, session, now);
        break;
    }
    case RSM_FP_DEL: {
        char cs[STORE_CALLSIGN_MAX];
        long long cid = rsm_get_i64(r);
        rsm_get_str(r, cs, sizeof cs);
        if (!r->err)
            rc = o->fp_delete(d, (int)cid, cs);
        break;
    }
    case RSM_SECTOR_CLAIM: {
        store_sector c, res;
        long long now;
        rsm_dec_sector(r, &c);
        now = rsm_get_i64(r);
        memset(&res, 0, sizeof res);
        if (!r->err)
            rc = o->sector_claim(d, &c, now, &res);
        res_rc(out, rc);
        put_sector(out, &res);
        return;
    }
    case RSM_SECTOR_RELEASE: {
        char sec[STORE_SECTOR_MAX];
        long long session;
        rsm_get_str(r, sec, sizeof sec);
        session = rsm_get_i64(r);
        if (!r->err)
            rc = o->sector_release(d, sec, session);
        break;
    }
    case RSM_BOOKING_CREATE: {
        store_booking b;
        memset(&b, 0, sizeof b);
        b.id = rsm_get_i64(r);
        b.cid = (int)rsm_get_i64(r);
        rsm_get_str(r, b.callsign, sizeof b.callsign);
        b.starts_at = rsm_get_i64(r);
        b.ends_at = rsm_get_i64(r);
        b.created_at = rsm_get_i64(r);
        if (!r->err)
            rc = o->booking_create(d, &b);
        res_rc(out, rc);
        rsm_put_i64(out, b.id);
        return;
    }
    case RSM_BOOKING_DELETE: {
        long long id = rsm_get_i64(r), cid = rsm_get_i64(r);
        if (!r->err)
            rc = o->booking_delete(d, id, (int)cid);
        break;
    }
    case RSM_BAN_ADD: {
        store_ban b;
        memset(&b, 0, sizeof b);
        b.id = rsm_get_i64(r);
        rsm_get_str(r, b.kind, sizeof b.kind);
        rsm_get_str(r, b.target, sizeof b.target);
        rsm_get_str(r, b.reason, sizeof b.reason);
        b.by_cid = (int)rsm_get_i64(r);
        b.created_at = rsm_get_i64(r);
        b.expires_at = rsm_get_i64(r);
        if (!r->err)
            rc = o->ban_add(d, &b);
        res_rc(out, rc);
        rsm_put_i64(out, b.id);
        return;
    }
    case RSM_BAN_LIFT: {
        long long id = rsm_get_i64(r);
        if (!r->err)
            rc = o->ban_lift(d, id);
        break;
    }
    case RSM_AUDIT_APPEND: {
        store_audit a;
        memset(&a, 0, sizeof a);
        a.id = rsm_get_i64(r);
        a.at = rsm_get_i64(r);
        a.actor_cid = (int)rsm_get_i64(r);
        rsm_get_str(r, a.action, sizeof a.action);
        rsm_get_str(r, a.target, sizeof a.target);
        rsm_get_str(r, a.detail, sizeof a.detail);
        if (!r->err)
            rc = o->audit_append(d, &a);
        res_rc(out, rc);
        rsm_put_i64(out, a.id);
        return;
    }
    case RSM_LOAD:
        rc = apply_load(m, r);
        break;
    case RSM_BLOCK_SET: {
        long long cid = rsm_get_i64(r), blocked = rsm_get_i64(r), on = rsm_get_i64(r), now = rsm_get_i64(r);
        if (!r->err)
            rc = o->block_set(d, (int)cid, (int)blocked, on != 0, now);
        break;
    }
    case RSM_NOP:
        rc = 0;
        break;
    default:
        /* A record of a newer release: applying anything after it would make
         * this member's data differ from the others'. Stop here. */
        halt(m, "the group's log holds a write (operation %d) that needs a newer openfsd: update this "
                "server",
             op);
        rc = -1;
        break;
    }
    res_rc(out, rc);
}

/* ---- compatibility levels ---- */

void rsm_set_compat(rsm *m, int compat, int compat_min)
{
    mutex_lock(&m->mu);
    m->compat = compat > 0 ? compat : OPENFSD_COMPAT;
    m->compat_min = compat_min > 0 ? compat_min : OPENFSD_COMPAT_MIN;
    mutex_unlock(&m->mu);
}

int rsm_level(rsm *m)
{
    int v;
    mutex_lock(&m->mu);
    v = m->level;
    mutex_unlock(&m->mu);
    return v;
}

int rsm_op_level(int op)
{
    /* Every op so far is from level 1. A new op appends its code here with
     * the level that introduced it. */
    if ((op >= RSM_USER_INSERT && op <= RSM_OP_STORE_MAX) || (op >= RSM_MEMBER_SET && op <= RSM_LEVEL_SET))
        return 1;
    return 0;
}

int rsm_halted(rsm *m, char *why, size_t cap)
{
    int h;
    mutex_lock(&m->mu);
    h = m->halted;
    if (h && why != NULL && cap > 0)
        snprintf(why, cap, "%s", m->halt_why);
    mutex_unlock(&m->mu);
    return h;
}

/* Can this member run a group at level L? Otherwise halt, saying why. */
static int level_ok(rsm *m, int level)
{
    if (level > m->compat) {
        halt(m, "the group runs at compatibility level %d; openfsd " OPENFSD_VERSION " supports up to %d: update "
                "this server",
             level, m->compat);
        return 0;
    }
    if (level < m->compat_min) {
        halt(m, "the group runs at compatibility level %d; openfsd " OPENFSD_VERSION " needs at least %d: update "
                "this server to a release that runs at level %d first",
             level, m->compat_min, level);
        return 0;
    }
    return 1;
}

static int apply_level(rsm *m, rsm_rd *r)
{
    uint32_t level = rsm_get_u32(r);
    int schema;
    if (r->err || level == 0 || level > 0x7fffffffu)
        return -1;
    if ((int)level <= m->level)
        return 0; /* proposed twice, or already there by a snapshot */
    if (!level_ok(m, (int)level))
        return -1;
    schema = schema_at((int)level);
    if (schema < 0 || db_set_level(m->db, schema, (int)level) != 0) {
        halt(m, "moving this member's database to compatibility level %u failed: restart it", (unsigned)level);
        return -1;
    }
    mutex_lock(&m->mu);
    m->level = (int)level;
    m->meta_version++;
    mutex_unlock(&m->mu);
    log_info("cluster: the group runs at compatibility level %u (database schema %d)", (unsigned)level, schema);
    return 0;
}

static void sm_apply(void *ctx, const raft_entry *e, buf *result)
{
    rsm *m = ctx;
    rsm_rd r;
    int op;
    uint64_t origin = 0, seq = 0, chain;
    unsigned char idx[8];
    const dd_ent *dup = NULL;

    /* Halted: apply nothing more (the group stops the node; it rebuilds
     * from the snapshot and the log when it starts again, updated). */
    if (m->halted || !level_ok(m, m->level))
        return;
    if (e->type == RAFT_ENTRY_NORMAL) {
        rsm_rd_init(&r, e->data, e->len);
        if (rsm_get_u8(&r) != RSM_VERSION) {
            halt(m, "the group's log holds a record of a newer format: update this server");
            return;
        } else {
            op = (int)rsm_get_u8(&r);
            origin = rsm_get_u64(&r);
            seq = rsm_get_u64(&r);
            if (origin && seq)
                dup = dd_lookup(m, origin, seq);
            if (dup) {
                buf_put(result, dup->res, dup->len);
            } else {
                if (op >= RSM_MEMBER_SET && op < RSM_NOP)
                    res_rc(result, apply_meta(m, op, &r));
                else if (op == RSM_LEVEL_SET)
                    res_rc(result, apply_level(m, &r));
                else
                    apply_store(m, op, &r, result);
                if (m->halted)
                    return; /* nothing of this record counts */
                if (origin && seq &&
                    dd_record(m, origin, seq, e->index, result->p, result->len) != 0)
                    log_error("cluster: out of memory recording a write result; this node may answer "
                              "a retried write twice");
            }
        }
    }
    put_at(idx, e->index);
    mutex_lock(&m->mu);
    chain = fnv(m->chain ? m->chain : 0xcbf29ce484222325ull, idx, 8);
    if (e->type == RAFT_ENTRY_NORMAL) {
        chain = fnv(chain, e->data, e->len);
        chain = fnv(chain, result->p, result->len);
    }
    m->chain = chain;
    m->applied = e->index;
    mutex_unlock(&m->mu);
}

/* ---- snapshots ---- */

static int sm_save(void *ctx, buf *out)
{
    rsm *m = ctx;
    size_t i, k, at;
    mutex_lock(&m->mu);
    if (m->halted) {
        /* Records after the halt were not applied: a snapshot now would
         * stand for state this member does not have. */
        mutex_unlock(&m->mu);
        return -1;
    }
    buf_put(out, SNAP_MAGIC, 8);
    rsm_put_u32(out, SNAP_VERSION);
    rsm_put_u64(out, m->applied);
    rsm_put_u64(out, m->chain);
    rsm_put_u32(out, (uint32_t)m->n_members);
    for (i = 0; i < m->n_members; i++) {
        rsm_put_u64(out, m->members[i].id);
        rsm_put_u8(out, m->members[i].role);
        rsm_put_str(out, m->members[i].addr);
        rsm_put_raw(out, m->members[i].pub, 32);
    }
    rsm_put_u32(out, (uint32_t)m->n_keys);
    for (i = 0; i < m->n_keys; i++) {
        rsm_put_u32(out, m->keys[i].id);
        rsm_put_i64(out, m->keys[i].created);
        rsm_put_raw(out, m->keys[i].key, 32);
    }
    mutex_unlock(&m->mu);
    rsm_put_u32(out, (uint32_t)m->n_origins);
    for (i = 0; i < m->n_origins; i++) {
        const dd_origin *o = m->origins[i];
        rsm_put_u64(out, o->origin);
        rsm_put_u64(out, o->last_index);
        rsm_put_u32(out, o->count);
        /* oldest first */
        for (k = 0; k < o->count; k++) {
            const dd_ent *e = &o->ring[(o->head + RSM_DEDUP - o->count + k) % RSM_DEDUP];
            rsm_put_u64(out, e->seq);
            rsm_put_bytes(out, e->res, e->len);
        }
    }
    at = out->len;
    rsm_put_u64(out, 0);
    if (out->err || db_image(m->db, out) != 0)
        return -1;
    put_at((unsigned char *)out->p + at, (uint64_t)(out->len - at - 8));
    mutex_lock(&m->mu);
    m->snaps_saved++;
    mutex_unlock(&m->mu);
    return out->err ? -1 : 0;
}

static int sm_restore(void *ctx, const unsigned char *p, size_t n)
{
    rsm *m = ctx;
    rsm_rd r;
    char magic[8];
    uint64_t applied, chain, dblen;
    uint32_t nm, nk, no, i, k;
    rsm_member *mem;
    rsm_key keys[RSM_MAX_KEYS];
    const unsigned char *db_p;
    int schema = 0, level = 0;

    mem = calloc(RSM_MAX_MEMBERS, sizeof *mem);
    if (mem == NULL)
        return -1;
    memset(keys, 0, sizeof keys);
    rsm_rd_init(&r, p, n);
    rsm_get_raw(&r, magic, 8);
    if (r.err || memcmp(magic, SNAP_MAGIC, 8) != 0 || rsm_get_u32(&r) != SNAP_VERSION)
        goto bad;
    applied = rsm_get_u64(&r);
    chain = rsm_get_u64(&r);
    nm = rsm_get_u32(&r);
    if (nm > RSM_MAX_MEMBERS)
        goto bad;
    for (i = 0; i < nm; i++) {
        mem[i].id = rsm_get_u64(&r);
        mem[i].role = (uint8_t)rsm_get_u8(&r);
        rsm_get_str(&r, mem[i].addr, sizeof mem[i].addr);
        rsm_get_raw(&r, mem[i].pub, 32);
    }
    nk = rsm_get_u32(&r);
    if (nk > RSM_MAX_KEYS)
        goto bad;
    for (i = 0; i < nk; i++) {
        keys[i].id = rsm_get_u32(&r);
        keys[i].created = rsm_get_i64(&r);
        rsm_get_raw(&r, keys[i].key, 32);
    }
    no = rsm_get_u32(&r);
    if (r.err || no > RSM_MAX_ORIGINS)
        goto bad;
    dd_free(m);
    for (i = 0; i < no; i++) {
        uint64_t origin = rsm_get_u64(&r), last = rsm_get_u64(&r);
        uint32_t cnt = rsm_get_u32(&r);
        if (r.err || cnt > RSM_DEDUP)
            goto bad_dd;
        for (k = 0; k < cnt; k++) {
            uint64_t seq = rsm_get_u64(&r);
            size_t len;
            const unsigned char *res = rsm_get_bytes(&r, &len);
            if (r.err || dd_record(m, origin, seq, last, res, len) != 0)
                goto bad_dd;
        }
    }
    dblen = rsm_get_u64(&r);
    if (r.err || dblen != r.n - r.off)
        goto bad_dd;
    db_p = r.p + r.off;
    /* Check the image's level and schema before anything is overwritten:
     * a snapshot of a group that moved past this binary must not leave a
     * database it cannot read. */
    if (db_image_info(db_p, (size_t)dblen, &schema, &level) != 0)
        goto bad_dd;
    if (level == 0)
        level = 1; /* made before levels were recorded */
    if (!level_ok(m, level) || schema > DB_SCHEMA_VERSION) {
        if (!m->halted)
            halt(m, "a snapshot of the group has database schema %d; openfsd " OPENFSD_VERSION " reads up to %d: "
                    "update this server",
                 schema, DB_SCHEMA_VERSION);
        dd_free(m);
        free(mem);
        return -1;
    }
    if (db_replace(m->db, db_p, (size_t)dblen, schema_at(level)) != 0)
        goto bad_dd;
    mutex_lock(&m->mu);
    m->level = level;
    memcpy(m->members, mem, nm * sizeof *mem);
    m->n_members = nm;
    memcpy(m->keys, keys, sizeof keys);
    m->n_keys = nk;
    m->applied = applied;
    m->chain = chain;
    m->meta_version++;
    m->snaps_restored++;
    mutex_unlock(&m->mu);
    free(mem);
    if (m->hooks.on_config)
        m->hooks.on_config(m->hooks.ctx, NULL);
    return 0;
bad_dd:
    dd_free(m);
bad:
    free(mem);
    log_error("cluster: snapshot is malformed");
    return -1;
}

const raft_sm rsm_sm = {sm_apply, sm_save, sm_restore};

/* ---- seeding a new group from a database ---- */

/* Open a seed source at this binary's schema without changing it. A
 * read-only open first: it refuses a schema newer than this binary, a
 * database of an earlier release and one with no openfsd data, before
 * anything is written. A SQLite source is then copied with the online
 * backup API to `work` (a running server may keep writing to it) and the
 * copy is opened read-write, which migrates an older schema; a PostgreSQL
 * source is reopened read-write, which migrates an older schema in place
 * (as starting this release's server on it would). */
static store *open_seed_source(const char *source, const char *work)
{
    store_options o;
    store *s;
    char err[512];
    memset(&o, 0, sizeof o);
    o.spec = source;
    o.readonly = 1;
    o.pool = 2;
    s = store_open_ex(&o);
    if (s == NULL) {
        log_error("cluster: seed: cannot read the source as a database of this openfsd release");
        return NULL;
    }
    store_close(s);
    o.readonly = 0;
    if (store_spec_is_pg(source))
        return store_open_ex(&o);
    remove_db_files(work);
    if (db_backup_file(source, work, NULL, err, sizeof err) != 0) {
        log_error("cluster: seed: copying the source failed: %s", err);
        return NULL;
    }
    o.spec = work;
    s = store_open_ex(&o);
    if (s == NULL)
        remove_db_files(work);
    return s;
}

int rsm_seed(rsm *m, const char *source, const char *work, const rsm_member *dir, size_t nd, uint64_t index,
             long long *rows)
{
    store *src;
    rsm_member sorted[RSM_MAX_MEMBERS];
    size_t i, k, which = 0;
    uint64_t chain = 0xcbf29ce484222325ull;
    int rc = -1, cmp;

    if (nd == 0 || nd > RSM_MAX_MEMBERS || index == 0 || m->applied != 0 || work == NULL)
        return -1;
    for (i = 0; i < nd; i++) {
        if (dir[i].id == 0 || dir[i].role < RSM_ROLE_VOTER || dir[i].role > RSM_ROLE_SPARE)
            return -1;
        for (k = i; k > 0 && sorted[k - 1].id > dir[i].id; k--)
            sorted[k] = sorted[k - 1];
        if (k > 0 && sorted[k - 1].id == dir[i].id)
            return -1;
        sorted[k] = dir[i];
    }
    src = open_seed_source(source, work);
    if (src == NULL)
        return -1;
    /* A new group starts at this binary's level, with its schema (the
     * source's, migrated in the work copy). */
    if (db_set_level(m->db, DB_SCHEMA_VERSION, m->compat) != 0)
        goto out;
    mutex_lock(&m->mu);
    m->level = m->compat;
    mutex_unlock(&m->mu);
    if (store_copy(src, m->db, rows) != 0) {
        log_error("cluster: seed: copying the tables failed");
        goto out;
    }
    /* Read both sides back and compare every row of every table. */
    cmp = store_compare(src, m->db, &which);
    if (cmp != 0) {
        log_error("cluster: seed: the copy does not match the source%s%s", cmp > 0 ? " in table " : "",
                  cmp > 0 ? store_tables[which].name : "");
        goto out;
    }
    for (i = 0; i < store_n_tables; i++) {
        unsigned char h[32];
        long long n;
        if (store_digest(m->db, &store_tables[i], h, &n) != 0)
            goto out;
        chain = fnv(chain, h, sizeof h);
    }
    mutex_lock(&m->mu);
    memcpy(m->members, sorted, nd * sizeof *sorted);
    m->n_members = nd;
    m->n_keys = 0;
    m->applied = index;
    m->chain = chain;
    m->meta_version++;
    mutex_unlock(&m->mu);
    rc = 0;
out:
    store_close(src);
    if (!store_spec_is_pg(source))
        remove_db_files(work);
    return rc;
}

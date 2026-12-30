/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The replicated SQLite backend of store/backend.h: a cluster group's store.
 *
 * Writes become operation records (rsm.h) proposed through the group and
 * return once committed on a majority and applied to the local copy.
 * Reads that grant authority (an account by CID for a login, a ban check, a
 * sector) first pass a linearizable read barrier (a lease read on the
 * leader, ReadIndex elsewhere); display reads come straight from the local
 * copy. Without a majority writes and authority reads fail (-1) and
 * store_unavailable says why; display reads keep working.
 */
#include <stdlib.h>
#include <string.h>

#include "cluster/group.h"
#include "cluster/rsm.h"
#include "core/log.h"
#include "core/text.h"
#include "store/backend.h"
#include "text/server.h"

typedef struct {
    store base;
    group *g;
    store *local;
} repl_store;

store *repl_store_new(group *g);
void repl_store_free(store *s);

#define R(s) ((repl_store *)(void *)(s))

/* Propose op; on success leave rd at the payload after the return code. */
static int write_op(store *s, buf *op, buf *res, rsm_rd *rd)
{
    int rc;
    if (op->err)
        return -1;
    rc = group_propose(R(s)->g, op->p, op->len, res);
    if (rc != 0) {
        if (rc == GROUP_EUNAVAILABLE)
            log_warn(TE(server_cluster_log_write_refused), GROUP_READONLY_TEXT);
        return -1;
    }
    return rsm_result_rc(rd, res->p, res->len);
}

/* A write whose only result is the return code. */
static int simple(store *s, buf *op)
{
    buf res;
    rsm_rd rd;
    int rc;
    buf_init(&res, RSM_MAX_RESULT);
    rc = write_op(s, op, &res, &rd);
    buf_free(&res);
    buf_free(op);
    return rc;
}

static int barrier(store *s)
{
    int rc = group_barrier(R(s)->g);
    if (rc != 0 && rc == GROUP_EUNAVAILABLE)
        log_warn(TE(server_cluster_log_read_refused), GROUP_READONLY_TEXT);
    return rc == 0 ? 0 : -1;
}

#define LOCAL(s) (R(s)->local)
#define LOPS(s) (LOCAL(s)->ops)

/* The group owns its store and frees it in group_stop. */
static void r_close(store *s) { (void)s; }
static int r_ping(store *s) { return LOPS(s)->ping(LOCAL(s)); }
/* Each write is its own entry: a multi-call transaction is not atomic
 * across the group (openfsd migrate into a cluster loads row by row). */
static int r_begin(store *s) { (void)s; return 0; }
static int r_commit(store *s) { (void)s; return 0; }
static int r_rollback(store *s)
{
    (void)s;
    log_error(TE(server_cluster_log_no_rollback));
    return -1;
}

static const char *r_unavailable(store *s)
{
    return group_writable(R(s)->g) ? NULL : GROUP_READONLY_TEXT;
}

/* ---- accounts ---- */

static int r_user_get(store *s, int cid, store_user *out)
{
    if (barrier(s) != 0)
        return -1;
    return LOPS(s)->user_get(LOCAL(s), cid, out);
}

static int r_user_insert(store *s, store_user *u)
{
    buf op, res;
    rsm_rd rd;
    int rc;
    buf_init(&op, 4096);
    buf_init(&res, RSM_MAX_RESULT);
    rsm_enc_user(&op, RSM_USER_INSERT, u);
    rc = write_op(s, &op, &res, &rd);
    if (rc == 0) {
        long long cid = rsm_get_i64(&rd);
        if (rd.err)
            rc = -1;
        else
            u->cid = (int)cid;
    }
    buf_free(&op);
    buf_free(&res);
    return rc;
}

static int r_user_update(store *s, const store_user *u)
{
    buf op;
    buf_init(&op, 4096);
    rsm_enc_user(&op, RSM_USER_UPDATE, u);
    return simple(s, &op);
}

static int r_user_delete(store *s, int cid)
{
    buf op;
    buf_init(&op, 64);
    rsm_op_begin(&op, RSM_USER_DELETE);
    rsm_put_i64(&op, cid);
    return simple(s, &op);
}

static int r_user_count(store *s, int *out) { return LOPS(s)->user_count(LOCAL(s), out); }

static int r_user_list(store *s, const char *query, int offset, store_user *out, int cap, int *n, int *total)
{
    return LOPS(s)->user_list(LOCAL(s), query, offset, out, cap, n, total);
}

/* ---- settings ---- */

static int r_config_get(store *s, const char *key, char *out, size_t cap)
{
    return LOPS(s)->config_get(LOCAL(s), key, out, cap);
}

static int r_config_set(store *s, const char *key, const char *value)
{
    buf op;
    buf_init(&op, 16384);
    rsm_enc_config_set(&op, key, value);
    return simple(s, &op);
}

static int r_config_each(store *s, void (*fn)(void *ctx, const char *key, const char *value), void *ctx)
{
    return LOPS(s)->config_each(LOCAL(s), fn, ctx);
}

static int r_config_range(store *s, const char *lo, const char *hi,
                          void (*fn)(void *ctx, const char *key, const char *value), void *ctx)
{
    return LOPS(s)->config_range(LOCAL(s), lo, hi, fn, ctx);
}

/* ---- web sessions ---- */

static int r_session_create(store *s, const unsigned char id_hash[32], int cid, const unsigned char csrf[32],
                            long long expires_at)
{
    buf op;
    buf_init(&op, 256);
    rsm_op_begin(&op, RSM_SESSION_CREATE);
    rsm_put_raw(&op, id_hash, 32);
    rsm_put_i64(&op, cid);
    rsm_put_raw(&op, csrf, 32);
    rsm_put_i64(&op, expires_at);
    return simple(s, &op);
}

/* Local: a web request reads its session on every call; a revoked session
 * lingers on a follower for at most the replication delay. */
static int r_session_get(store *s, const unsigned char id_hash[32], int *cid, unsigned char csrf[32],
                         long long *expires_at)
{
    return LOPS(s)->session_get(LOCAL(s), id_hash, cid, csrf, expires_at);
}

static int r_session_delete(store *s, const unsigned char id_hash[32])
{
    buf op;
    buf_init(&op, 128);
    rsm_op_begin(&op, RSM_SESSION_DELETE);
    rsm_put_raw(&op, id_hash, 32);
    return simple(s, &op);
}

static int r_session_delete_cid(store *s, int cid)
{
    buf op;
    buf_init(&op, 64);
    rsm_op_begin(&op, RSM_SESSION_DELETE_CID);
    rsm_put_i64(&op, cid);
    return simple(s, &op);
}

static int r_session_delete_cid_except(store *s, int cid, const unsigned char keep[32])
{
    buf op;
    buf_init(&op, 128);
    rsm_op_begin(&op, RSM_SESSION_DELETE_CID_EXCEPT);
    rsm_put_i64(&op, cid);
    rsm_put_raw(&op, keep, 32);
    return simple(s, &op);
}

static int r_session_purge(store *s, long long now)
{
    buf op;
    buf_init(&op, 64);
    rsm_op_begin(&op, RSM_SESSION_PURGE);
    rsm_put_i64(&op, now);
    return simple(s, &op);
}

static int r_session_beyond(store *s, int cid, int keep, unsigned char (*out)[32], int cap, int *n)
{
    return LOPS(s)->session_beyond(LOCAL(s), cid, keep, out, cap, n);
}

/* ---- API tokens ---- */

static int r_token_create(store *s, int cid, const char *name, const unsigned char hash[32], long long created_at,
                          long long expires_at, long long *id)
{
    buf op, res;
    rsm_rd rd;
    int rc;
    buf_init(&op, 512);
    buf_init(&res, RSM_MAX_RESULT);
    rsm_op_begin(&op, RSM_TOKEN_CREATE);
    rsm_put_i64(&op, cid);
    rsm_put_str(&op, name);
    rsm_put_raw(&op, hash, 32);
    rsm_put_i64(&op, created_at);
    rsm_put_i64(&op, expires_at);
    rc = write_op(s, &op, &res, &rd);
    if (rc == 0) {
        long long v = rsm_get_i64(&rd);
        if (rd.err)
            rc = -1;
        else if (id)
            *id = v;
    }
    buf_free(&op);
    buf_free(&res);
    return rc;
}

/* A write (it stamps last_used_at). While read-only the token is checked
 * against the local copy without the stamp, so API clients keep reading. */
static int r_token_find(store *s, const unsigned char hash[32], long long now, store_token *out)
{
    buf op, res;
    rsm_rd rd;
    int rc;
    if (!group_writable(R(s)->g))
        return LOPS(s)->token_find(LOCAL(s), hash, now, out);
    buf_init(&op, 128);
    buf_init(&res, RSM_MAX_RESULT);
    rsm_op_begin(&op, RSM_TOKEN_FIND);
    rsm_put_raw(&op, hash, 32);
    rsm_put_i64(&op, now);
    rc = write_op(s, &op, &res, &rd);
    if (rc == 0) {
        rsm_dec_token(&rd, out);
        if (rd.err)
            rc = -1;
    }
    buf_free(&op);
    buf_free(&res);
    return rc;
}

static int r_token_list(store *s, int cid, store_token *out, int cap, int *n)
{
    return LOPS(s)->token_list(LOCAL(s), cid, out, cap, n);
}

static int r_token_delete(store *s, long long id, int cid)
{
    buf op;
    buf_init(&op, 64);
    rsm_op_begin(&op, RSM_TOKEN_DELETE);
    rsm_put_i64(&op, id);
    rsm_put_i64(&op, cid);
    return simple(s, &op);
}

static int r_token_delete_cid(store *s, int cid)
{
    buf op;
    buf_init(&op, 64);
    rsm_op_begin(&op, RSM_TOKEN_DELETE_CID);
    rsm_put_i64(&op, cid);
    return simple(s, &op);
}

static int r_token_purge(store *s, long long now)
{
    buf op;
    buf_init(&op, 64);
    rsm_op_begin(&op, RSM_TOKEN_PURGE);
    rsm_put_i64(&op, now);
    return simple(s, &op);
}

static int r_token_count(store *s, int cid, int *out) { return LOPS(s)->token_count(LOCAL(s), cid, out); }

/* ---- flight plans ---- */

static int r_fp_put(store *s, store_flightplan *fp, long long now)
{
    buf op, res;
    rsm_rd rd;
    int rc;
    buf_init(&op, 4096);
    buf_init(&res, RSM_MAX_RESULT);
    rsm_op_begin(&op, RSM_FP_PUT);
    rsm_put_i64(&op, fp->id);
    rsm_put_i64(&op, fp->cid);
    rsm_put_i64(&op, fp->session_id);
    rsm_put_str(&op, fp->callsign);
    rsm_put_i64(&op, fp->revision);
    rsm_put_str(&op, fp->plan);
    rsm_put_i64(&op, fp->filed_at);
    rsm_put_i64(&op, fp->updated_at);
    rsm_put_i64(&op, now);
    rsm_put_i64(&op, fp->changed_ms);
    rc = write_op(s, &op, &res, &rd);
    if (rc == 0 || rc == STORE_CONFLICT) { /* the row written, or the newer one kept */
        store_flightplan x;
        rsm_dec_fp(&rd, &x);
        if (rd.err)
            rc = -1;
        else
            *fp = x;
    }
    buf_free(&op);
    buf_free(&res);
    return rc;
}

/* A relink at login reads what the last filing wrote, wherever it was
 * filed: a linearizable read. */
static int r_fp_get(store *s, int cid, const char *callsign, store_flightplan *out)
{
    if (barrier(s) != 0)
        return -1;
    return LOPS(s)->fp_get(LOCAL(s), cid, callsign, out);
}

static int r_fp_list_cid(store *s, int cid, int offset, store_flightplan *out, int cap, int *n)
{
    return LOPS(s)->fp_list_cid(LOCAL(s), cid, offset, out, cap, n);
}

static int r_fp_touch(store *s, int cid, const char *callsign, long long session, long long now)
{
    buf op;
    buf_init(&op, 128);
    rsm_op_begin(&op, RSM_FP_TOUCH);
    rsm_put_i64(&op, cid);
    rsm_put_str(&op, callsign);
    rsm_put_i64(&op, session);
    rsm_put_i64(&op, now);
    return simple(s, &op);
}

static int r_fp_delete(store *s, int cid, const char *callsign)
{
    buf op;
    buf_init(&op, 128);
    rsm_op_begin(&op, RSM_FP_DEL);
    rsm_put_i64(&op, cid);
    rsm_put_str(&op, callsign);
    return simple(s, &op);
}

static int r_fp_purge(store *s, long long before)
{
    buf op;
    buf_init(&op, 64);
    rsm_op_begin(&op, RSM_FP_PURGE);
    rsm_put_i64(&op, before);
    return simple(s, &op);
}

/* ---- sectors ---- */

static int r_sector_claim(store *s, const store_sector *c, long long now, store_sector *out)
{
    buf op, res;
    rsm_rd rd;
    int rc;
    buf_init(&op, 1024);
    buf_init(&res, RSM_MAX_RESULT);
    rsm_enc_sector_claim(&op, c, now);
    rc = write_op(s, &op, &res, &rd);
    if (rc == 0 || rc == STORE_CONFLICT) {
        store_sector x;
        rsm_dec_sector(&rd, &x);
        if (rd.err)
            rc = -1;
        else if (out)
            *out = x;
    }
    buf_free(&op);
    buf_free(&res);
    return rc;
}

static int r_sector_release(store *s, const char *name, long long session)
{
    buf op;
    buf_init(&op, 256);
    rsm_enc_sector_release(&op, name, session);
    return simple(s, &op);
}

static int r_sector_get(store *s, const char *name, store_sector *out)
{
    if (barrier(s) != 0)
        return -1;
    return LOPS(s)->sector_get(LOCAL(s), name, out);
}

static int r_sector_list(store *s, store_sector *out, int cap, int *n)
{
    return LOPS(s)->sector_list(LOCAL(s), out, cap, n);
}

/* ---- bookings ---- */

static int r_booking_create(store *s, store_booking *b)
{
    buf op, res;
    rsm_rd rd;
    int rc;
    buf_init(&op, 512);
    buf_init(&res, RSM_MAX_RESULT);
    rsm_op_begin(&op, RSM_BOOKING_CREATE);
    rsm_put_i64(&op, b->id);
    rsm_put_i64(&op, b->cid);
    rsm_put_str(&op, b->callsign);
    rsm_put_i64(&op, b->starts_at);
    rsm_put_i64(&op, b->ends_at);
    rsm_put_i64(&op, b->created_at);
    rc = write_op(s, &op, &res, &rd);
    if (rc == 0) {
        long long v = rsm_get_i64(&rd);
        if (rd.err)
            rc = -1;
        else
            b->id = v;
    }
    buf_free(&op);
    buf_free(&res);
    return rc;
}

static int r_booking_delete(store *s, long long id, int cid)
{
    buf op;
    buf_init(&op, 64);
    rsm_op_begin(&op, RSM_BOOKING_DELETE);
    rsm_put_i64(&op, id);
    rsm_put_i64(&op, cid);
    return simple(s, &op);
}

static int r_booking_list(store *s, long long from, long long to, store_booking *out, int cap, int *n)
{
    return LOPS(s)->booking_list(LOCAL(s), from, to, out, cap, n);
}

/* ---- bans ---- */

static int r_ban_add(store *s, store_ban *b)
{
    buf op, res;
    rsm_rd rd;
    int rc;
    buf_init(&op, 1024);
    buf_init(&res, RSM_MAX_RESULT);
    rsm_op_begin(&op, RSM_BAN_ADD);
    rsm_put_i64(&op, b->id);
    rsm_put_str(&op, b->kind);
    rsm_put_str(&op, b->target);
    rsm_put_str(&op, b->reason);
    rsm_put_i64(&op, b->by_cid);
    rsm_put_i64(&op, b->created_at);
    rsm_put_i64(&op, b->expires_at);
    rc = write_op(s, &op, &res, &rd);
    if (rc == 0) {
        long long v = rsm_get_i64(&rd);
        if (rd.err)
            rc = -1;
        else
            b->id = v;
    }
    buf_free(&op);
    buf_free(&res);
    return rc;
}

static int r_ban_lift(store *s, long long id)
{
    buf op;
    buf_init(&op, 64);
    rsm_op_begin(&op, RSM_BAN_LIFT);
    rsm_put_i64(&op, id);
    return simple(s, &op);
}

static int r_ban_find(store *s, const char *kind, const char *target, long long now, store_ban *out)
{
    if (barrier(s) != 0)
        return -1;
    return LOPS(s)->ban_find(LOCAL(s), kind, target, now, out);
}

static int r_ban_list(store *s, int offset, store_ban *out, int cap, int *n, int *total)
{
    return LOPS(s)->ban_list(LOCAL(s), offset, out, cap, n, total);
}

/* ---- audit ---- */

static int r_audit_append(store *s, store_audit *a)
{
    buf op, res;
    rsm_rd rd;
    int rc;
    buf_init(&op, 2048);
    buf_init(&res, RSM_MAX_RESULT);
    rsm_enc_audit(&op, a);
    rc = write_op(s, &op, &res, &rd);
    if (rc == 0) {
        long long v = rsm_get_i64(&rd);
        if (rd.err)
            rc = -1;
        else
            a->id = v;
    }
    buf_free(&op);
    buf_free(&res);
    return rc;
}

/* ---- user blocks ---- */

static int r_block_set(store *s, int cid, int blocked_cid, int on, long long now)
{
    buf op;
    buf_init(&op, 128);
    rsm_op_begin(&op, RSM_BLOCK_SET);
    rsm_put_i64(&op, cid);
    rsm_put_i64(&op, blocked_cid);
    rsm_put_i64(&op, on);
    rsm_put_i64(&op, now);
    return simple(s, &op);
}

static int r_block_list(store *s, int cid, int *out, int cap, int *n)
{
    int rc = barrier(s); /* blocks decide who may peer: an authority read */
    if (rc != 0)
        return rc;
    return LOPS(s)->block_list(LOCAL(s), cid, out, cap, n);
}

/* ---- languages ---- */

static int r_language_set(store *s, int cid, const char *tag)
{
    buf op;
    if (group_level(R(s)->g) < rsm_op_level(RSM_LANGUAGE_SET))
        return STORE_TOO_OLD;
    buf_init(&op, 128);
    rsm_op_begin(&op, RSM_LANGUAGE_SET);
    rsm_put_i64(&op, cid);
    rsm_put_str(&op, tag);
    return simple(s, &op);
}

static int r_language_get(store *s, int cid, char *out, size_t cap)
{
    return LOPS(s)->language_get(LOCAL(s), cid, out, cap);
}

static int r_audit_list(store *s, long long before_id, store_audit *out, int cap, int *n)
{
    return LOPS(s)->audit_list(LOCAL(s), before_id, out, cap, n);
}

/* ---- whole tables ---- */

static int r_dump(store *s, const store_table *t, int (*fn)(void *ctx, const store_value *row), void *ctx)
{
    return LOPS(s)->dump(LOCAL(s), t, fn, ctx);
}

static int r_load(store *s, const store_table *t, const store_value *row)
{
    buf op;
    size_t i;
    buf_init(&op, RAFT_MAX_ENTRY);
    rsm_op_begin(&op, RSM_LOAD);
    rsm_put_str(&op, t->name);
    rsm_put_u32(&op, (uint32_t)t->n_cols);
    for (i = 0; i < t->n_cols; i++) {
        rsm_put_u8(&op, row[i].null ? 1u : 0u);
        if (row[i].null)
            continue;
        if (t->cols[i].type == STORE_INT)
            rsm_put_i64(&op, row[i].i);
        else
            rsm_put_bytes(&op, row[i].p, row[i].n);
    }
    return simple(s, &op);
}

static const store_ops repl_store_ops = {
    .name = "replicated-sqlite",
    .close = r_close,
    .ping = r_ping,
    .begin = r_begin,
    .commit = r_commit,
    .rollback = r_rollback,
    .user_get = r_user_get,
    .user_insert = r_user_insert,
    .user_update = r_user_update,
    .user_delete = r_user_delete,
    .user_count = r_user_count,
    .user_list = r_user_list,
    .config_get = r_config_get,
    .config_set = r_config_set,
    .config_each = r_config_each,
    .config_range = r_config_range,
    .session_create = r_session_create,
    .session_get = r_session_get,
    .session_delete = r_session_delete,
    .session_delete_cid = r_session_delete_cid,
    .session_delete_cid_except = r_session_delete_cid_except,
    .session_purge = r_session_purge,
    .session_beyond = r_session_beyond,
    .token_create = r_token_create,
    .token_find = r_token_find,
    .token_list = r_token_list,
    .token_delete = r_token_delete,
    .token_delete_cid = r_token_delete_cid,
    .token_purge = r_token_purge,
    .token_count = r_token_count,
    .fp_put = r_fp_put,
    .fp_get = r_fp_get,
    .fp_list_cid = r_fp_list_cid,
    .fp_touch = r_fp_touch,
    .fp_delete = r_fp_delete,
    .fp_purge = r_fp_purge,
    .sector_claim = r_sector_claim,
    .sector_release = r_sector_release,
    .sector_get = r_sector_get,
    .sector_list = r_sector_list,
    .booking_create = r_booking_create,
    .booking_delete = r_booking_delete,
    .booking_list = r_booking_list,
    .ban_add = r_ban_add,
    .ban_lift = r_ban_lift,
    .ban_find = r_ban_find,
    .ban_list = r_ban_list,
    .block_set = r_block_set,
    .block_list = r_block_list,
    .language_set = r_language_set,
    .language_get = r_language_get,
    .audit_append = r_audit_append,
    .audit_list = r_audit_list,
    .dump = r_dump,
    .load = r_load,
    .unavailable = r_unavailable,
};

store *repl_store_new(group *g)
{
    repl_store *r = calloc(1, sizeof *r);
    if (r == NULL)
        return NULL;
    r->base.ops = &repl_store_ops;
    r->g = g;
    r->local = group_local_store(g);
    return &r->base;
}

void repl_store_free(store *s) { free(s); }

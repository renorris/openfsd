/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: ATC sectors and flight plans, the state that outlives a
 * connection (and a restart).
 *
 * Sectors: the authority (cfg.authority; by default the store's
 * store_sector_claim, run on worker threads) grants a claim under a fencing
 * term and a lease. While the owner is online its leases are renewed; when
 * it drops (or the server stops) the lease is set to end sector_grace_ms
 * later, so the sector is held for the owner's resume, here or after a
 * restart. This server keeps a cache of the claims it knows of, to answer
 * the obvious cases without a round trip and to give sectors back on
 * resume.
 *
 * Flight plans: kept in the store by account and session, as the FSD `$FP`
 * fields (store_flightplan.plan), so the web layer reads one format. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/text.h"
#include "net/loop.h"
#include "text/server.h"
#include "v2srv/internal.h"

#define RENEW_MS 30000

/* ---- jobs ---------------------------------------------------------------------- */

static void job_run(job *j) { ((v2s_job *)j)->run((v2s_job *)j); }

static void job_done(job *j)
{
    v2s_job *vj = (v2s_job *)j;
    vj->v->jobs--;
    vj->done(vj);
}

void v2s_submit(v2srv *v, v2s_job *j)
{
    j->v = v;
    j->base.run = job_run;
    j->base.done = job_done;
    v->jobs++;
    if (v->w != NULL && !v->stopping) {
        workers_submit(v->w, &j->base);
    } else {
        job_run(&j->base);
        job_done(&j->base);
    }
}

static void free_done(v2s_job *j) { free(j); }

static void fp_purged(v2s_job *j)
{
    j->v->fp_purging = 0;
    free(j);
}

long long v2s_unix_ms(const v2srv *v)
{
    if (v->cfg.unix_ms)
        return v->cfg.unix_ms(v->cfg.unix_ud);
    return loop_unix_us() / 1000;
}

store *v2s_db(const v2srv *v) { return v->cfg.db ? v->cfg.db : v->own_db; }

/* ---- the default authority: the store ----------------------------------------------- */

/* The store keeps sector times in unix seconds (as a cluster's sector calls
 * do); this server works in milliseconds. */
static void want_to_s(store_sector *w, long long *now)
{
    w->claimed_at /= 1000;
    w->lease_until = (w->lease_until + 999) / 1000;
    *now /= 1000;
}

static void row_to_ms(store_sector *r)
{
    r->claimed_at *= 1000;
    r->lease_until *= 1000;
}

typedef struct {
    v2s_job j;
    store *db;
    store_sector want;
    long long now, takeover;
    v2srv_claim_result r;
    v2srv_claim_done done;
    void *ctx;
} claim_job;

static void claim_run(v2s_job *vj)
{
    claim_job *c = (claim_job *)vj;
    memset(&c->r, 0, sizeof c->r);
    want_to_s(&c->want, &c->now);
    c->r.rc = store_sector_claim(c->db, &c->want, c->now, &c->r.row);
    if (c->r.rc == STORE_CONFLICT && c->takeover != 0 && c->r.row.owner_session == c->takeover &&
        c->r.row.owner_cid == c->want.owner_cid) {
        /* The same account's dropped session: this login replaces it. */
        if (store_sector_release(c->db, c->want.name, c->takeover) == 0)
            c->r.rc = store_sector_claim(c->db, &c->want, c->now, &c->r.row);
    }
    if (c->r.rc == 0 || c->r.rc == STORE_CONFLICT)
        row_to_ms(&c->r.row);
}

static void claim_fin(v2s_job *vj)
{
    claim_job *c = (claim_job *)vj;
    if (c->done)
        c->done(c->ctx, &c->r);
    free(c);
}

static void store_claim(void *ud, const store_sector *want, long long now, long long takeover, v2srv_claim_done done,
                        void *ctx)
{
    v2srv *v = ud;
    claim_job *c = calloc(1, sizeof *c);
    if (c == NULL) {
        v2srv_claim_result r;
        memset(&r, 0, sizeof r);
        r.rc = -1;
        if (done)
            done(ctx, &r);
        return;
    }
    c->db = v2s_db(v);
    c->want = *want;
    c->now = now;
    c->takeover = takeover;
    c->done = done;
    c->ctx = ctx;
    c->j.run = claim_run;
    c->j.done = claim_fin;
    v2s_submit(v, &c->j);
}

typedef struct {
    v2s_job j;
    store *db;
    char name[STORE_SECTOR_MAX];
    long long session;
} release_job;

static void release_run(v2s_job *vj)
{
    release_job *r = (release_job *)vj;
    (void)store_sector_release(r->db, r->name, r->session);
}

static void store_release(void *ud, const char *name, long long session)
{
    v2srv *v = ud;
    release_job *r = calloc(1, sizeof *r);
    if (r == NULL)
        return;
    r->db = v2s_db(v);
    v2s_strcpy(r->name, sizeof r->name, name);
    r->session = session;
    r->j.run = release_run;
    r->j.done = free_done;
    v2s_submit(v, &r->j);
}

static const v2srv_authority *authority(v2srv *v, v2srv_authority *tmp)
{
    if (v->cfg.authority.claim)
        return &v->cfg.authority;
    tmp->ud = v;
    tmp->claim = store_claim;
    tmp->release = store_release;
    return tmp;
}

/* ---- the cache ---------------------------------------------------------------------- */

static v2s_sector *sector_find(v2srv *v, const char *name)
{
    size_t i;
    for (i = 0; i < v->nsectors; i++)
        if (v->sectors[i].used && strcmp(v->sectors[i].name, name) == 0)
            return &v->sectors[i];
    return NULL;
}

static v2s_sector *sector_new(v2srv *v, const char *name)
{
    v2s_sector *x = NULL;
    size_t i;
    for (i = 0; i < v->nsectors && x == NULL; i++)
        if (!v->sectors[i].used)
            x = &v->sectors[i];
    if (x == NULL) {
        if (v->nsectors == v->capsectors) {
            size_t ncap = v->capsectors ? v->capsectors * 2u : 16u;
            v2s_sector *ns = realloc(v->sectors, ncap * sizeof *ns);
            if (ns == NULL)
                return NULL;
            v->sectors = ns;
            v->capsectors = ncap;
        }
        x = &v->sectors[v->nsectors++];
    }
    memset(x, 0, sizeof *x);
    v2s_strcpy(x->name, sizeof x->name, name);
    x->used = 1;
    return x;
}

static void cache_set(v2srv *v, const store_sector *row, int held)
{
    v2s_sector *x = sector_find(v, row->name);
    if (x == NULL && (x = sector_new(v, row->name)) == NULL)
        return;
    x->owner = (uint64_t)row->owner_session;
    x->cid = row->owner_cid;
    x->term = row->term;
    x->lease_until = row->lease_until;
    x->held = (uint8_t)held;
}

void v2s_sectors_load(v2srv *v)
{
    store_sector *rows;
    int n = 0, i, held = 0;
    long long now = v2s_unix_ms(v);
    if (v->cfg.authority.claim)
        return;
    rows = calloc(256, sizeof *rows);
    if (rows == NULL)
        return;
    if (store_sector_list(v2s_db(v), rows, 256, &n) == 0) {
        for (i = 0; i < n; i++) {
            row_to_ms(&rows[i]);
            if (rows[i].owner_cid == 0 || rows[i].lease_until <= now)
                continue;
            cache_set(v, &rows[i], 1); /* its owner may resume after the restart */
            held++;
        }
    }
    free(rows);
    if (held)
        log_info(TE(server_v2_log_sectors_held), held);
}

/* ---- sessions -------------------------------------------------------------------------- */

static void result(v2s_sess *s, const char *name, uint8_t res, long long term, uint64_t owner, const char *msg)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_SECTOR_RESULT);
    m.u.sector_result.sector = slice_cstr(name);
    m.u.sector_result.result = res;
    m.u.sector_result.term = (uint64_t)term;
    m.u.sector_result.owner = owner;
    m.u.sector_result.message = slice_cstr(msg ? msg : "");
    (void)v2s_send(s, &m);
}

/* Verified controller: owns the sector its label names (HANDLE_BIND bit 0). */
int v2s_owns_sector(const v2s_sess *s)
{
    int i;
    for (i = 0; i < V2S_MAX_SECTORS; i++)
        if (s->sectors[i][0] && strcmp(s->sectors[i], s->label) == 0)
            return 1;
    return 0;
}

/* Ownership changed: receivers see the verified flag change. */
static void rebind(v2s_sess *s)
{
    world_info in;
    if (s->slot == WORLD_NONE)
        return;
    v2s_world_info(s, &in);
    world_set_info(s->srv->wd, s->slot, &in);
}

static int own_has(const v2s_sess *s, const char *name)
{
    int i;
    for (i = 0; i < V2S_MAX_SECTORS; i++)
        if (s->sectors[i][0] && strcmp(s->sectors[i], name) == 0)
            return 1;
    return 0;
}

static int own_add(v2s_sess *s, const char *name)
{
    int i;
    if (own_has(s, name))
        return 0;
    for (i = 0; i < V2S_MAX_SECTORS; i++)
        if (!s->sectors[i][0]) {
            v2s_strcpy(s->sectors[i], sizeof s->sectors[i], name);
            return 0;
        }
    return -1;
}

static void own_del(v2s_sess *s, const char *name)
{
    int i;
    for (i = 0; i < V2S_MAX_SECTORS; i++)
        if (strcmp(s->sectors[i], name) == 0)
            s->sectors[i][0] = '\0';
}

static int own_count(const v2s_sess *s)
{
    int i, n = 0;
    for (i = 0; i < V2S_MAX_SECTORS; i++)
        n += s->sectors[i][0] != '\0';
    return n;
}

typedef struct {
    v2srv *v;
    uint64_t session;
    char name[V2S_SECTOR_MAX + 1];
} claim_ctx;

static void claim_answer(void *vctx, const v2srv_claim_result *r)
{
    claim_ctx *c = vctx;
    v2srv *v = c->v;
    v2s_sess *s = v2s_find(v, c->session);
    v2srv_authority tmp;
    const v2srv_authority *a = authority(v, &tmp);
    if (r->rc == 0) {
        if (s == NULL || s->state != VS_ONLINE || (!own_has(s, c->name) && own_count(s) >= V2S_MAX_SECTORS)) {
            /* Gone while asking (or too many now): give it back. */
            a->release(a->ud, c->name, (long long)c->session);
            free(c);
            return;
        }
        cache_set(v, &r->row, 0);
        (void)own_add(s, c->name);
        log_info(TE(server_v2_log_sector_owned), s->label, (unsigned long long)s->id, c->name, r->row.term);
        result(s, c->name, V2_SECTOR_GRANTED, r->row.term, 0, NULL);
        rebind(s);
    } else if (s != NULL && s->state == VS_ONLINE) {
        if (r->rc == STORE_CONFLICT) {
            v2s_sess *o = v2s_find(v, (uint64_t)r->row.owner_session);
            int held = o == NULL ? !r->owner_elsewhere : o->state != VS_ONLINE;
            cache_set(v, &r->row, held);
            result(s, c->name, held ? V2_SECTOR_HELD : V2_SECTOR_DENIED, r->row.term, (uint64_t)r->row.owner_session,
                   held ? TL(s->lang, server_v2_sector_held) : TL(s->lang, server_v2_sector_owned));
        } else {
            result(s, c->name, V2_SECTOR_DENIED, 0, 0, TL(s->lang, server_v2_sector_unavailable));
        }
    }
    free(c);
}

void v2s_sector_claim(v2s_sess *s, const v2_sector_claim *cl)
{
    v2srv *v = s->srv;
    char name[V2S_SECTOR_MAX + 1];
    v2s_sector *x;
    v2srv_authority tmp;
    const v2srv_authority *a = authority(v, &tmp);
    store_sector want;
    claim_ctx *c;
    long long now = v2s_unix_ms(v), takeover = 0;
    size_t n = cl->sector.n < V2S_SECTOR_MAX ? cl->sector.n : V2S_SECTOR_MAX;
    if (n >= STORE_SECTOR_MAX)
        n = STORE_SECTOR_MAX - 1u;
    memcpy(name, cl->sector.p, n);
    name[n] = '\0';
    x = sector_find(v, name);
    if (x != NULL && x->owner == s->id && own_has(s, name)) {
        result(s, name, V2_SECTOR_GRANTED, x->term, 0, TL(s->lang, server_v2_sector_already_yours));
        return;
    }
    if (!own_has(s, name) && own_count(s) >= V2S_MAX_SECTORS) {
        char why[300];
        text_snprintf(why, sizeof why, TL(s->lang, server_v2_sector_too_many), V2S_MAX_SECTORS);
        result(s, name, V2_SECTOR_DENIED, 0, 0, why);
        return;
    }
    if (x != NULL && x->owner != s->id && x->lease_until > now) {
        v2s_sess *o = v2s_find(v, x->owner);
        if (o != NULL && o->state == VS_ONLINE) {
            result(s, name, V2_SECTOR_DENIED, x->term, x->owner, TL(s->lang, server_v2_sector_owned));
            return;
        }
        if (x->cid == s->cid)
            takeover = (long long)x->owner; /* the same account came back without resuming */
    }
    if (!v2s_write_ok(s, V2_MSG_SECTOR_CLAIM, 0))
        return;
    c = calloc(1, sizeof *c);
    if (c == NULL) {
        result(s, name, V2_SECTOR_DENIED, 0, 0, TL(s->lang, server_v2_sector_busy));
        return;
    }
    c->v = v;
    c->session = s->id;
    memcpy(c->name, name, n + 1u);
    memset(&want, 0, sizeof want);
    memcpy(want.name, name, n + 1u);
    want.owner_cid = s->cid;
    want.owner_session = (long long)s->id;
    v2s_strcpy(want.callsign, sizeof want.callsign, s->label);
    want.lease_until = now + (long long)v->cfg.sector_grace_ms;
    a->claim(a->ud, &want, now, takeover, claim_answer, c);
}

void v2s_sector_release(v2s_sess *s, const char *name, int notify)
{
    v2srv *v = s->srv;
    v2s_sector *x = sector_find(v, name);
    v2srv_authority tmp;
    const v2srv_authority *a = authority(v, &tmp);
    long long term;
    if (x == NULL || x->owner != s->id || !own_has(s, name)) {
        if (notify)
            result(s, name, V2_SECTOR_DENIED, x ? x->term : 0, x ? x->owner : 0,
                   TL(s->lang, server_v2_sector_not_yours));
        return;
    }
    term = x->term;
    a->release(a->ud, name, (long long)s->id);
    memset(x, 0, sizeof *x);
    own_del(s, name);
    if (notify) {
        result(s, name, V2_SECTOR_RELEASED, term, 0, NULL);
        rebind(s);
    }
}

static void renew(v2srv *v, const v2s_sess *s, v2s_sector *x, long long until)
{
    v2srv_authority tmp;
    const v2srv_authority *a = authority(v, &tmp);
    store_sector want;
    memset(&want, 0, sizeof want);
    v2s_strcpy(want.name, sizeof want.name, x->name);
    want.owner_cid = s->cid;
    want.owner_session = (long long)s->id;
    v2s_strcpy(want.callsign, sizeof want.callsign, s->label);
    want.lease_until = until;
    x->lease_until = until;
    a->claim(a->ud, &want, v2s_unix_ms(v), 0, NULL, NULL);
}

void v2s_sectors_leave(v2s_sess *s, int hold)
{
    v2srv *v = s->srv;
    long long until = v2s_unix_ms(v) + (long long)v->cfg.sector_grace_ms;
    int i;
    for (i = 0; i < V2S_MAX_SECTORS; i++) {
        v2s_sector *x;
        if (!s->sectors[i][0])
            continue;
        x = sector_find(v, s->sectors[i]);
        if (x != NULL && x->owner == s->id) {
            if (hold) {
                renew(v, s, x, until); /* the grace starts now */
                x->held = 1;
            } else {
                v2srv_authority tmp;
                const v2srv_authority *a = authority(v, &tmp);
                a->release(a->ud, x->name, (long long)s->id);
                memset(x, 0, sizeof *x);
            }
        }
        s->sectors[i][0] = '\0';
    }
}

static void sectors_resume_now(v2s_sess *s)
{
    v2srv *v = s->srv;
    long long now = v2s_unix_ms(v);
    size_t i;
    int any = 0;
    for (i = 0; i < v->nsectors; i++) {
        v2s_sector *x = &v->sectors[i];
        if (!x->used || x->owner != s->id || x->lease_until <= now)
            continue;
        if (own_add(s, x->name) != 0)
            continue;
        x->held = 0;
        renew(v, s, x, now + (long long)v->cfg.sector_grace_ms);
        result(s, x->name, V2_SECTOR_GRANTED, x->term, 0, TL(s->lang, server_v2_sector_resumed));
        any = 1;
    }
    if (any)
        rebind(s);
}

/* A controller resuming: the sectors it held may be known only to the
 * store (it resumed on another node of a cluster, whose replicated store
 * has the claims), so look there first. */
#define RESUME_ROWS 256

typedef struct {
    v2s_job j;
    store *db;
    uint64_t session;
    long long now;
    int n;
    store_sector rows[RESUME_ROWS];
} resume_job;

static void resume_run(v2s_job *vj)
{
    resume_job *r = (resume_job *)vj;
    int n = 0, i;
    r->n = 0;
    if (store_sector_list(r->db, r->rows, RESUME_ROWS, &n) != 0)
        return;
    for (i = 0; i < n; i++) {
        row_to_ms(&r->rows[i]);
        if (r->rows[i].owner_session == (long long)r->session && r->rows[i].owner_cid != 0 &&
            r->rows[i].lease_until > r->now)
            r->rows[r->n++] = r->rows[i];
    }
}

static void resume_fin(v2s_job *vj)
{
    resume_job *r = (resume_job *)vj;
    v2srv *v = r->j.v;
    v2s_sess *s = v2s_find(v, r->session);
    int i;
    if (s != NULL && s->state == VS_ONLINE) {
        for (i = 0; i < r->n; i++) {
            v2s_sector *x = sector_find(v, r->rows[i].name);
            if (x == NULL || x->owner != r->session)
                cache_set(v, &r->rows[i], 1);
        }
        sectors_resume_now(s);
    }
    free(r);
}

/* The authority says which sectors the session holds (cfg.held). */
typedef struct {
    v2srv *v;
    uint64_t session;
} held_ctx;

static void held_answer(void *vctx, const store_sector *rows, int n)
{
    held_ctx *c = vctx;
    v2srv *v = c->v;
    v2s_sess *s = v2s_find(v, c->session);
    int i;
    free(c);
    if (s == NULL || s->state != VS_ONLINE)
        return;
    for (i = 0; i < n; i++) {
        v2s_sector *x = sector_find(v, rows[i].name);
        if (rows[i].owner_session == (long long)s->id && (x == NULL || x->owner != s->id))
            cache_set(v, &rows[i], 1);
    }
    sectors_resume_now(s);
}

void v2s_sectors_resume(v2s_sess *s)
{
    v2srv *v = s->srv;
    resume_job *r;
    if (s->role == V2_ROLE_ATC && v->cfg.held != NULL) {
        held_ctx *c = calloc(1, sizeof *c);
        if (c != NULL) {
            c->v = v;
            c->session = s->id;
            v->cfg.held(v->cfg.held_ud, (long long)s->id, v2s_unix_ms(v), held_answer, c);
            return;
        }
    }
    if (s->role != V2_ROLE_ATC || v->cfg.authority.claim != NULL || v2s_db(v) == NULL ||
        (r = calloc(1, sizeof *r)) == NULL) {
        sectors_resume_now(s);
        return;
    }
    r->db = v2s_db(v);
    r->session = s->id;
    r->now = v2s_unix_ms(v);
    r->j.run = resume_run;
    r->j.done = resume_fin;
    v2s_submit(v, &r->j);
}

void v2s_sectors_renew(v2srv *v)
{
    long long now = v2s_unix_ms(v);
    size_t i;
    if (now < v->next_renew_ms)
        return;
    v->next_renew_ms = now + RENEW_MS;
    for (i = 0; i < v->nsectors; i++) {
        v2s_sector *x = &v->sectors[i];
        v2s_sess *s;
        if (!x->used || x->held)
            continue;
        s = v2s_find(v, x->owner);
        if (s != NULL && s->state == VS_ONLINE)
            renew(v, s, x, now + (long long)v->cfg.sector_grace_ms);
    }
}

void v2s_sectors_expire(v2srv *v)
{
    long long now = v2s_unix_ms(v);
    size_t i;
    for (i = 0; i < v->nsectors; i++) {
        v2s_sector *x = &v->sectors[i];
        if (x->used && x->held && now >= x->lease_until) {
            log_info(TE(server_v2_log_sector_released), x->name);
            memset(x, 0, sizeof *x); /* the lease lapsed in the authority too */
        }
    }
    v2s_sectors_renew(v);
}

/* ---- flight plans ----------------------------------------------------------------------- */

/* Plans are kept by account and label (store_flightplan): one per
 * (cid, label). A pilot session that goes online, resumes or takes a new
 * label gets the stored plan of its account and label if that plan was
 * active within cfg.fp_relink_s, and it is announced to controllers as if
 * just filed. While attached, the plan's activity is refreshed every
 * FP_TOUCH_MS (so a session that ended without notice, in a crash, still
 * relinks for most of the window); when the session ends or changes
 * label, its plan's window starts again from then. */

typedef struct {
    v2s_job j;
    store *db;
    store_flightplan fp;
    long long now, since; /* unix s */
    int op;               /* FP_PUT, FP_TOUCH, FP_FIND, FP_PURGE */
    int rc;
    uint64_t session;
    uint32_t seq;         /* the session's fp_seq when asked */
} fp_job;

enum { FP_PUT, FP_TOUCH, FP_FIND, FP_PURGE };

static long long relink_s(const v2srv *v) { return v->cfg.fp_relink_s ? (long long)v->cfg.fp_relink_s : 86400; }

long long v2s_fp_touch_ms(const v2srv *v)
{
    long long ms = relink_s(v) * 1000 / 8;
    return ms < 60000 ? 60000 : ms > 3 * 3600000LL ? 3 * 3600000LL : ms;
}

static void fp_run(v2s_job *vj)
{
    fp_job *f = (fp_job *)vj;
    switch (f->op) {
    case FP_PUT:
        f->rc = store_fp_put(f->db, &f->fp, f->now);
        if (f->rc == STORE_CONFLICT)
            log_info(TE(server_v2_log_plan_changed_since), f->fp.callsign, f->fp.cid);
        else if (f->rc != 0)
            log_warn(TE(server_v2_log_plan_store_failed), f->fp.callsign, f->fp.cid);
        break;
    case FP_TOUCH:
        f->rc = store_fp_touch(f->db, f->fp.cid, f->fp.callsign, f->fp.session_id, f->now);
        break;
    case FP_FIND:
        f->rc = store_fp_find(f->db, f->fp.cid, f->fp.callsign, f->since, &f->fp);
        break;
    default:
        f->rc = store_fp_purge(f->db, f->since);
        if (f->rc != 0)
            log_warn(TE(server_v2_log_plan_purge_failed));
        break;
    }
}

static fp_job *fp_job_new(v2s_sess *s, int op)
{
    fp_job *f = calloc(1, sizeof *f);
    if (f == NULL)
        return NULL;
    f->db = v2s_db(s->srv);
    f->op = op;
    f->session = s->id;
    f->seq = s->fp_seq;
    f->fp.cid = s->cid;
    f->fp.session_id = (long long)s->id;
    v2s_strcpy(f->fp.callsign, sizeof f->fp.callsign, s->label);
    f->now = v2s_unix_ms(s->srv) / 1000;
    f->since = f->now - relink_s(s->srv);
    f->j.run = fp_run;
    f->j.done = free_done;
    return f;
}

int v2s_fp_set_fields(v2s_sess *s, slice fields, uint32_t revision)
{
    /* Own buffers: this runs from FSD's handlers too, possibly while the
     * server's line and message buffers are in use further up. */
    v2_fsdmap map;
    v2_resolver r;
    v2_fsd_result res;
    uint8_t *copy = NULL;
    buf line, mb;
    int rc = -1;
    buf_init(&line, FSD_MAX_LINE + 64u);
    buf_init(&mb, 2u * FSD_MAX_LINE + 64u);
    buf_puts(&line, "$FP");
    buf_puts(&line, s->peer ? fsd_peer_alias(s->peer) : s->label); /* what the resolver knows it by */
    buf_puts(&line, ":*A:");
    buf_put(&line, fields.p, fields.n);
    v2s_resolver(s, &r);
    v2_fsdmap_init(&map, &r, NULL);
    if (line.err || v2_fsd_to_v2(&map, slice_make(line.p, line.len), &res) != V2_FSD_MSG ||
        res.msg.type != V2_MSG_FLIGHT_PLAN)
        goto out;
    res.msg.u.fp.op = V2_FP_FILE;
    res.msg.u.fp.subject = s->id;
    res.msg.u.fp.from = s->id;
    res.msg.u.fp.to.kind = V2_DEST_ALL_ATC;
    res.msg.u.fp.revision = revision;
    if (v2_msg_encode(&mb, &res.msg) != V2_MSG_OK || mb.err || (copy = malloc(mb.len)) == NULL)
        goto out;
    memcpy(copy, mb.p, mb.len);
    free(s->fp);
    s->fp = copy;
    s->fp_len = mb.len;
    s->fp_rev = revision;
    rc = 0;
out:
    buf_free(&line);
    buf_free(&mb);
    return rc;
}

/* A stored plan for s (a lookup's answer): attached and announced. */
static void fp_attach(v2srv *v, v2s_sess *s, const store_flightplan *fp)
{
    if (v2s_fp_set_fields(s, slice_cstr(fp->plan), fp->revision > 0 ? (uint32_t)fp->revision : 1u) != 0) {
        log_warn(TE(server_v2_log_plan_malformed), s->label, s->cid);
        return;
    }
    s->fp_changed_ms = fp->changed_ms; /* unchanged: a write of it again never beats a newer change */
    v->st.fp_relinked++;
    log_info(TE(server_v2_log_plan_relinked), s->label, (unsigned long long)s->id, s->cid, (unsigned)s->fp_rev);
    if (!s->fp_known)
        v2s_fp_announce(s);
    v2s_fp_touch(s); /* attached: its window restarts, and it names this session */
}

static void fp_found(v2s_job *vj)
{
    fp_job *f = (fp_job *)vj;
    v2srv *v = vj->v;
    v2s_sess *s = v2s_find(v, f->session);
    /* Still the same question: online, the same label (no LABEL_SET since),
     * and no plan filed meanwhile. */
    if (f->rc == 0 && s != NULL && s->state == VS_ONLINE && s->fp == NULL && s->fp_seq == f->seq &&
        f->fp.cid == s->cid && f->fp.active_at >= f->since)
        fp_attach(v, s, &f->fp);
    if (s != NULL && s->fp_seq == f->seq)
        s->fp_known = 0; /* whatever comes from now on is news */
    free(f);
}

static void fp_hook_found(void *ctx, int rc, const store_flightplan *fp)
{
    fp_job *f = ctx;
    f->rc = rc;
    if (rc == 0 && fp != NULL)
        f->fp = *fp;
    f->j.v->jobs--;
    fp_found(&f->j);
}

void v2s_fp_changed(v2s_sess *s)
{
    long long t = v2s_unix_ms(s->srv);
    s->fp_changed_ms = t > s->fp_changed_ms ? t : s->fp_changed_ms + 1;
}

void v2s_fp_store(v2s_sess *s)
{
    v2srv *v = s->srv;
    v2_msg m;
    v2_fsdmap map;
    v2_resolver r;
    fp_job *f;
    const char *fields, *end, *c1, *c2;
    size_t n;
    s->fp_store_due = 0;
    if (s->virt != NULL || s->fp == NULL || s->cid <= 0 ||
        v2_msg_decode(slice_make((const char *)s->fp, s->fp_len), &m) != V2_MSG_OK)
        return;
    /* Render as $FP<label>:<to>:<fields> and keep the fields. */
    m.u.fp.op = V2_FP_FILE;
    m.u.fp.from = s->id;
    m.u.fp.subject = s->id;
    m.u.fp.to.kind = V2_DEST_ALL_ATC;
    v2s_resolver(s, &r);
    v2_fsdmap_init(&map, &r, NULL);
    buf_reset(&v->lb);
    if (v2_fsd_from_v2(&map, &m, &v->lb) != 1 || v->lb.err)
        return;
    end = v->lb.p + v->lb.len;
    c1 = memchr(v->lb.p, ':', v->lb.len);
    c2 = c1 ? memchr(c1 + 1, ':', (size_t)(end - c1 - 1)) : NULL;
    if (c2 == NULL)
        return;
    fields = c2 + 1;
    n = (size_t)(end - fields);
    while (n > 0 && (fields[n - 1u] == '\n' || fields[n - 1u] == '\r'))
        n--;
    f = fp_job_new(s, FP_PUT);
    if (f == NULL || n >= sizeof f->fp.plan) {
        free(f);
        return;
    }
    memcpy(f->fp.plan, fields, n);
    f->fp.plan[n] = '\0';
    f->fp.changed_ms = s->fp_changed_ms;
    s->fp_touch_ms = v2s_unix_ms(v);
    if (v->cfg.hooks.fp_put != NULL) {
        /* The core keeps it (src/ctl). */
        f->fp.revision = (int)s->fp_rev;
        f->fp.updated_at = f->now;
        f->fp.active_at = f->now;
        v->cfg.hooks.fp_put(v->cfg.hooks.ud, &f->fp);
        free(f);
        return;
    }
    v2s_submit(v, &f->j);
}

void v2s_fp_touch(v2s_sess *s)
{
    v2srv *v = s->srv;
    fp_job *f;
    if (s->virt != NULL || s->cid <= 0 || s->label[0] == '\0')
        return;
    s->fp_touch_ms = v2s_unix_ms(v);
    if (v->cfg.hooks.fp_touch != NULL) {
        v->cfg.hooks.fp_touch(v->cfg.hooks.ud, s->cid, s->label, (long long)s->id);
        return;
    }
    f = fp_job_new(s, FP_TOUCH);
    if (f != NULL)
        v2s_submit(v, &f->j);
}

void v2s_fp_detach(v2s_sess *s)
{
    if (s->fp == NULL)
        return;
    /* Its window starts now. At shutdown the last refresh stands in (no
     * store write per session while the server stops). */
    if (!s->srv->stopping) {
        if (s->fp_store_due)
            v2s_fp_store(s); /* the latest change, which is also the end's activity */
        else
            v2s_fp_touch(s);
    }
    s->fp_store_due = 0;
    free(s->fp);
    s->fp = NULL;
    s->fp_len = 0;
    s->fp_rev = 0;
    s->fp_changed_ms = 0;
}

void v2s_fp_lookup(v2s_sess *s)
{
    v2srv *v = s->srv;
    fp_job *f;
    if (s->virt != NULL || s->fp != NULL || s->role != V2_ROLE_PILOT || s->cid <= 0 ||
        (v2s_db(v) == NULL && v->cfg.hooks.fp_get == NULL))
        return;
    f = fp_job_new(s, FP_FIND);
    if (f == NULL)
        return;
    f->j.done = fp_found;
    if (v->cfg.hooks.fp_get != NULL) {
        f->j.v = v;
        v->jobs++;
        v->cfg.hooks.fp_get(v->cfg.hooks.ud, s->cid, s->label, fp_hook_found, f);
        return;
    }
    v2s_submit(v, &f->j);
}

#define PURGE_EVERY_MS 3600000LL

/* Expired plans go hourly, where the plans are kept (not on an edge). */
static int purges(const v2srv *v) { return v->cfg.hooks.fp_put == NULL && v2s_db(v) != NULL && !v->fp_purging; }

uint64_t v2s_fp_purge_in(const v2srv *v, uint64_t most_ms)
{
    long long left;
    if (!purges(v))
        return most_ms;
    left = v->fp_purge_ms == 0 ? 0 : v->fp_purge_ms + PURGE_EVERY_MS - v2s_unix_ms(v);
    return left <= 0 ? 0 : (uint64_t)left < most_ms ? (uint64_t)left : most_ms;
}

void v2s_fp_housekeep(v2srv *v)
{
    long long now = v2s_unix_ms(v), every = v2s_fp_touch_ms(v);
    v2s_sess *s;
    for (s = v->all; s; s = s->all_next) {
        if (s->state != VS_ONLINE || s->fp == NULL || s->virt != NULL)
            continue;
        if (s->fp_store_due && v2s_write_take(s)) {
            s->fp_store_due = 0;
            v2s_fp_store(s);
        } else if (now - s->fp_touch_ms >= every) {
            v2s_fp_touch(s);
        }
    }
    if (purges(v) && (v->fp_purge_ms == 0 || now - v->fp_purge_ms >= PURGE_EVERY_MS)) {
        fp_job *f = calloc(1, sizeof *f);
        if (f == NULL)
            return;
        v->fp_purge_ms = now;
        v->fp_purging = 1;
        f->db = v2s_db(v);
        f->op = FP_PURGE;
        f->since = now / 1000 - relink_s(v);
        f->j.run = fp_run;
        f->j.done = fp_purged;
        v2s_submit(v, &f->j);
    }
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Sessions that were killed, and accounts that were changed: their resume
 * tokens are good for nothing.
 *
 * A token says what its account might do when it was made, and nobody asks the
 * store again. So whoever was thrown out must not come back with one, also not
 * after a restart: the list is kept in the store as well, as config rows
 *
 *   key    v2.killed.<edge>, and v2.killed.<edge>.<n> for n from 1 to 31
 *   value  <session, hexadecimal>:<until, Unix s>, separated by commas
 *
 * Several rows because a group takes no value of 8192 bytes or more
 * (cluster/rsm.c). An entry is in the same one each time, so few of them are
 * written for one change. Whoever reads them takes all that begin like that.
 *
 * An entry lasts as long as the newest token of its session could.
 *
 * Who is not online is not killed: somebody who left a minute ago has a good
 * token, and an account that is suspended now, or has another password, must not
 * come back with it. So accounts that were changed are in the row too, as
 *
 *   @<cid>/<epoch, hexadecimal>/<why>:<until, Unix s>
 *
 * (v2srv_account; a server of an older release skips what is no session). Tokens
 * carry the epoch of the account that logged in (token_make): one from before the
 * change has a lower one than the entry, and one of somebody who logged in since,
 * on whatever server, has not. */
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "crypto/crypto.h"
#include "fsd/control.h"
#include "text/server.h"
#include "text/web.h"
#include "v2srv/internal.h"

#define KILLED_PREFIX V2SRV_KILLED_ROWS
#define KILLED_ROW_MAX 8000u /* bytes of a row; in all rows room for thousands of entries */
#define KILLED_RETRY_MS 5000 /* after a write that failed */

int v2s_was_killed(const v2srv *v, uint64_t id)
{
    size_t i;
    for (i = 0; i < v->nkilled; i++)
        if (v->killed[i].id == id)
            return 1;
    return 0;
}

static int add(v2srv *v, uint64_t id, long long until)
{
    if (v->nkilled == v->capkilled) {
        size_t ncap = v->capkilled ? v->capkilled * 2u : 16u;
        void *n = realloc(v->killed, ncap * sizeof *v->killed);
        if (n == NULL) {
            log_error(TE(server_v2_log_no_memory_killed), (unsigned long long)id);
            return 0;
        }
        v->killed = n;
        v->capkilled = ncap;
    }
    v->killed[v->nkilled].id = id;
    v->killed[v->nkilled].until = until;
    v->nkilled++;
    return 1;
}

/* ---- accounts that were changed ------------------------------------------------------------- */

/* An edge that is cut off from its core goes on with the people it has. When it
 * is back it hears what was changed meanwhile, up to a day later. */
#define ACCOUNT_KEEP_S 86400
#define ACCOUNTS_MAX 1024u /* and beyond them those whose tokens could still be good */
/* A token may be of a later change than the one this server has heard of. It is
 * not of one so much later: such an epoch is a server's of an older release,
 * whose tokens have a random number there, or it is another account's that had
 * the same CID. */
#define EPOCHS_LATER FSD_EPOCHS_LATER

/* As long as the newest token there may be, and a minute for clocks that differ. */
static long long token_life(const v2srv *v)
{
    return (long long)v->cfg.resume_lifetime_s + V2S_TOKEN_REFRESH_MS / 1000 + 60;
}

int v2s_epoch_before(uint32_t epoch, uint32_t now) { return now - epoch - 1u < EPOCHS_LATER; }

static v2srv_account *account_find(const v2srv *v, int cid)
{
    size_t i;
    for (i = 0; i < v->naccounts; i++)
        if (v->accounts[i].cid == cid)
            return &v->accounts[i];
    return NULL;
}

int v2s_account_old(const v2srv *v, int cid, uint32_t epoch)
{
    const v2srv_account *a = account_find(v, cid);
    return a != NULL && epoch - a->epoch >= EPOCHS_LATER;
}

/* Not the same as v2s_account_old: a login was checked now, so an epoch that this
 * server cannot place is newer than what it has heard of. */
int v2srv_login_old(const v2srv *v, int cid, uint32_t epoch)
{
    const v2srv_account *a = account_find(v, cid);
    return a != NULL && v2s_epoch_before(epoch, a->epoch);
}

/* The core read the account after this server heard of that change, and says that
 * it is as it was before: its database was restored from a copy. That is how
 * things are now, whatever was heard. */
int v2s_core_login_old(v2srv *v, int cid, uint32_t epoch, uint32_t kills)
{
    v2srv_account *a = account_find(v, cid);
    if (a == NULL || !v2s_epoch_before(epoch, a->epoch))
        return 0;
    if (a->heard - kills - 1u < 0x80000000u) /* heard while the core was asked */
        return 1;
    a->epoch = epoch;
    v2s_killed_save(v);
    return 0;
}

text_ref v2s_login_old_text(const v2srv *v, int cid)
{
    const v2srv_account *a = account_find(v, cid);
    return v2srv_account_text(a != NULL ? a->why : V2SRV_ACCOUNT_CHANGED);
}

uint32_t v2s_login_epoch(const v2srv *v, int cid, int known, uint32_t epoch)
{
    const v2srv_account *a = account_find(v, cid);
    if (known)
        return epoch;
    if (a != NULL) /* the core checked this login after that change */
        return a->epoch;
    (void)crypto_random(&epoch, sizeof epoch); /* before every change there will be */
    return epoch;
}

text_ref v2srv_account_text(int why)
{
    return why == V2SRV_ACCOUNT_PASSWORD  ? TR(web_disconnect_password_changed)
           : why == V2SRV_ACCOUNT_DELETED ? TR(web_disconnect_account_deleted)
                                          : TR(web_disconnect_account_changed);
}

/* Room for one more. 0, or -1. */
static int account_room(v2srv *v)
{
    if (v->naccounts >= ACCOUNTS_MAX) { /* the oldest quarter goes */
        long long young = v2s_unix_ms(v) / 1000 + ACCOUNT_KEEP_S - token_life(v);
        size_t n = 0;
        while (n < ACCOUNTS_MAX / 4u && v->accounts[n].until < young)
            n++;
        v->naccounts -= n;
        memmove(v->accounts, v->accounts + n, v->naccounts * sizeof *v->accounts);
    }
    if (v->naccounts == v->capaccounts) {
        size_t ncap = v->capaccounts ? v->capaccounts * 2u : 16u;
        void *n = realloc(v->accounts, ncap * sizeof *v->accounts);
        if (n == NULL)
            return -1;
        v->accounts = n;
        v->capaccounts = ncap;
    }
    return 0;
}

/* Is a the later of two changes to one account? */
static int account_later(const v2srv_account *a, const v2srv_account *was)
{
    if (v2s_epoch_before(was->epoch, a->epoch))
        return 1;
    if (a->epoch == was->epoch || v2s_epoch_before(a->epoch, was->epoch))
        return 0;
    return a->until > was->until; /* the CID was deleted and imported again: another account */
}

/* 1 if that is new: who is online here with the account as it was goes. */
static int account_take(v2srv *v, const v2srv_account *a)
{
    v2s_sess *s;
    size_t i;
    if (a->cid < 1)
        return 0;
    for (i = 0; i < v->naccounts && v->accounts[i].cid != a->cid; i++)
        ;
    if (i < v->naccounts) {
        if (!account_later(a, &v->accounts[i]))
            return 0;
        v->naccounts--;
        memmove(v->accounts + i, v->accounts + i + 1u, (v->naccounts - i) * sizeof *v->accounts);
    }
    v->kills++;
    if (account_room(v) == 0) { /* in the order of their end, whoever is read first */
        for (i = v->naccounts++; i > 0 && v->accounts[i - 1u].until > a->until; i--)
            v->accounts[i] = v->accounts[i - 1u];
        v->accounts[i] = *a;
        v->accounts[i].heard = v->kills;
    } else {
        log_error(TE(server_v2_log_no_memory_account), a->cid);
    }
    for (s = v->all; s != NULL; s = s->all_next) /* closing only marks them */
        if (s->cid == a->cid && s->virt == NULL && s->state == VS_ONLINE && s->epoch - a->epoch >= EPOCHS_LATER)
            (void)v2srv_kick(v, s->id, text_get(s->lang, v2srv_account_text(a->why)));
    if (v->fsd != NULL)
        (void)fsd_disconnect_older(v->fsd, a->cid, a->epoch, v2srv_account_text(a->why));
    return 1;
}

void v2srv_account_changed(v2srv *v, int cid, uint32_t epoch, int why)
{
    v2srv_account a;
    if (v == NULL || v->cfg.hooks.login != NULL)
        return;
    memset(&a, 0, sizeof a);
    a.cid = cid;
    a.epoch = epoch;
    a.why = (uint8_t)why;
    a.until = v2s_unix_ms(v) / 1000 + ACCOUNT_KEEP_S;
    if (!account_take(v, &a))
        return;
    v2s_killed_save(v);
    if (v->cfg.hooks.account != NULL)
        v->cfg.hooks.account(v->cfg.hooks.ud, &a);
}

void v2srv_account_told(v2srv *v, const v2srv_account *a)
{
    if (account_take(v, a))
        v2s_killed_save(v);
}

int v2srv_account_at(const v2srv *v, size_t i, v2srv_account *out)
{
    if (i >= v->naccounts)
        return 0;
    *out = v->accounts[i];
    return 1;
}

/* ---- the rows in the store ----------------------------------------------------------------- */

typedef struct {
    v2s_job j;
    store *db;
    unsigned edge;
    buf text[V2S_KILLED_ROWS];
    uint64_t hash[V2S_KILLED_ROWS];
    unsigned char state[V2S_KILLED_ROWS]; /* 0: as it is in the store; 1: to be written; 2: could not be */
} save_job;

/* The key of a row; 1 + 5 digits of the edge, a point and two digits after the prefix. */
static void row_key(char *out, size_t cap, unsigned edge, unsigned row)
{
    size_t n;
    v2s_strcpy(out, cap, KILLED_PREFIX);
    n = v2s_putu(out, cap, strlen(out), edge, 10);
    if (row > 0 && n + 1u < cap) {
        out[n++] = '.';
        (void)v2s_putu(out, cap, n, row, 10);
    }
}

/* 0 for an empty text (FNV-1a). */
static uint64_t text_hash(const char *p)
{
    uint64_t h = 0xcbf29ce484222325u;
    if (*p == '\0')
        return 0;
    for (; *p; p++)
        h = (h ^ (unsigned char)*p) * 0x100000001b3u;
    return h ? h : 1u;
}

static void save_run(v2s_job *vj)
{
    save_job *s = (save_job *)vj;
    char key[sizeof KILLED_PREFIX + 16];
    unsigned i;
    for (i = V2S_KILLED_ROWS; i-- > 0;) { /* the first one last: a server of an older release had all in it */
        if (s->state[i] == 0)
            continue;
        row_key(key, sizeof key, s->edge, i);
        s->state[i] = store_config_set(s->db, key, s->text[i].p) == 0 ? 1u : 2u;
    }
}

static void save_free(save_job *s)
{
    unsigned i;
    for (i = 0; i < V2S_KILLED_ROWS; i++)
        buf_free(&s->text[i]);
    free(s);
}

static void save_failed(v2srv *v)
{
    log_warn(TE(server_v2_log_killed_not_kept));
    v->killed_dirty = 1;
    v->killed_retry_ms = v2s_wall_ms(v) + KILLED_RETRY_MS;
}

static void save_done(v2s_job *vj)
{
    save_job *s = (save_job *)vj;
    v2srv *v = vj->v;
    int failed = 0, again = v->killed_dirty;
    unsigned i;
    for (i = 0; i < V2S_KILLED_ROWS; i++) {
        if (s->state[i] == 1u)
            v->killed_rows[i] = s->hash[i];
        failed |= s->state[i] == 2u;
    }
    save_free(s);
    v->killed_saving = 0;
    if (failed)
        save_failed(v);
    else if (again)
        v2s_killed_save(v);
}

/* One entry, at most 16 + 1 + 20 characters and a comma; of an account, 1 + 10 + 1 + 8 + 1 + 3 before the colon. */
#define ENTRY_MAX 38u
#define ACCOUNT_ENTRY_MAX 46u

static unsigned row_of(uint64_t what, unsigned rows) { return (unsigned)((what ^ what >> 16 ^ what >> 32) % rows); }

/* The lists as text, in so many rows of at most max bytes: the newest that fit. */
static void put_lists(const v2srv *v, buf *out, unsigned rows, size_t max)
{
    size_t na[V2S_KILLED_ROWS] = {0}, nk[V2S_KILLED_ROWS] = {0}, half = max / 2u / ACCOUNT_ENTRY_MAX, i;
    long long now = v2s_unix_ms(v) / 1000;
    char hex[24];
    unsigned r;
    for (i = 0; i < v->naccounts; i++)
        na[row_of((uint64_t)v->accounts[i].cid, rows)] += v->accounts[i].until >= now;
    for (i = 0; i < v->nkilled; i++)
        nk[row_of(v->killed[i].id, rows)] += v->killed[i].until >= now;
    for (r = 0; r < rows; r++) { /* from here on: how many of the oldest are left out */
        size_t keep = (max - (na[r] < half ? na[r] : half) * ACCOUNT_ENTRY_MAX) / ENTRY_MAX;
        na[r] = na[r] > half ? na[r] - half : 0;
        nk[r] = nk[r] > keep ? nk[r] - keep : 0;
    }
    for (i = 0; i < v->nkilled; i++) {
        if (v->killed[i].until < now)
            continue;
        r = row_of(v->killed[i].id, rows);
        if (nk[r] > 0) {
            nk[r]--;
            continue;
        }
        if (out[r].len > 0)
            buf_putc(&out[r], ',');
        (void)v2s_putu(hex, sizeof hex, 0, v->killed[i].id, 16);
        buf_puts(&out[r], hex);
        buf_putc(&out[r], ':');
        buf_put_i64(&out[r], v->killed[i].until);
    }
    for (i = 0; i < v->naccounts; i++) {
        const v2srv_account *a = &v->accounts[i];
        if (a->until < now)
            continue;
        r = row_of((uint64_t)a->cid, rows);
        if (na[r] > 0) {
            na[r]--;
            continue;
        }
        if (out[r].len > 0)
            buf_putc(&out[r], ',');
        buf_putc(&out[r], '@');
        buf_put_i64(&out[r], a->cid);
        buf_putc(&out[r], '/');
        (void)v2s_putu(hex, sizeof hex, 0, a->epoch, 16);
        buf_puts(&out[r], hex);
        buf_putc(&out[r], '/');
        buf_put_i64(&out[r], a->why);
        buf_putc(&out[r], ':');
        buf_put_i64(&out[r], a->until);
    }
}

void v2srv_killed_list(const v2srv *v, buf *out, size_t max) { put_lists(v, out, 1, max); }

void v2s_killed_save(v2srv *v)
{
    save_job *s;
    unsigned i, n = 0;
    int err = 0;
    if (v->cfg.db == NULL)
        return; /* nothing here outlives the program */
    v->killed_dirty = 1;
    v->killed_retry_ms = 0;
    if (v->killed_saving)
        return;
    if ((s = calloc(1, sizeof *s)) == NULL) {
        save_failed(v);
        return;
    }
    for (i = 0; i < V2S_KILLED_ROWS; i++)
        buf_init(&s->text[i], KILLED_ROW_MAX + 2u);
    put_lists(v, s->text, V2S_KILLED_ROWS, KILLED_ROW_MAX);
    for (i = 0; i < V2S_KILLED_ROWS; i++) {
        buf_putc(&s->text[i], '\0');
        err |= s->text[i].err;
        s->hash[i] = s->text[i].err ? 0 : text_hash(s->text[i].p);
        s->state[i] = s->hash[i] != v->killed_rows[i];
        n += s->state[i];
    }
    if (err || n == 0) {
        save_free(s);
        v->killed_dirty = 0;
        if (err)
            save_failed(v);
        return;
    }
    s->db = v->cfg.db;
    s->edge = v->cfg.edge_id;
    s->j.run = save_run;
    s->j.done = save_done;
    v->killed_dirty = 0;
    v->killed_saving = 1;
    v2s_submit(v, &s->j);
}

void v2s_killed_tick(v2srv *v, long long now)
{
    if (v->killed_dirty && !v->killed_saving && now >= v->killed_retry_ms)
        v2s_killed_save(v);
}

/* ---- the list ---------------------------------------------------------------------------------- */

int v2s_killed_add(v2srv *v, uint64_t id)
{
    if (v2s_was_killed(v, id) || !add(v, id, v2s_unix_ms(v) / 1000 + token_life(v)))
        return 0;
    v->kills++;
    v2s_killed_save(v);
    return 1;
}

uint32_t v2srv_kills(const v2srv *v) { return v->kills; }

/* What comes before the next c, which goes too. */
static slice take(slice *rest, char c)
{
    size_t i;
    slice one;
    for (i = 0; i < rest->n && rest->p[i] != c; i++)
        ;
    one = slice_make(rest->p, i);
    *rest = slice_drop(*rest, i + 1u);
    return one;
}

/* <cid>/<epoch>/<why> */
static int read_account(slice text, long long until, v2srv_account *a)
{
    slice cid = take(&text, '/'), epoch = take(&text, '/');
    uint64_t e;
    int why;
    memset(a, 0, sizeof *a);
    if (slice_to_int(cid, 1, 2147483647, &a->cid) != 0 || slice_to_u64(epoch, 16, &e) != 0 || e > 0xffffffffu ||
        slice_to_int(text, 0, 255, &why) != 0)
        return -1;
    a->epoch = (uint32_t)e;
    a->why = (uint8_t)why;
    a->until = until;
    return 0;
}

size_t v2s_killed_read(v2srv *v, slice text, int tell)
{
    long long now = v2s_unix_ms(v) / 1000;
    size_t n = 0;
    while (text.n > 0) {
        slice until = take(&text, ','), id = take(&until, ':');
        uint64_t sid;
        int64_t t;
        if (id.n > 0 && id.p[0] == '@') {
            v2srv_account a;
            if (slice_to_i64(until, &t) == 0 && t >= now && read_account(slice_drop(id, 1), t, &a) == 0 &&
                account_take(v, &a)) {
                n++;
                if (tell && v->cfg.hooks.account != NULL)
                    v->cfg.hooks.account(v->cfg.hooks.ud, &a);
            }
            continue;
        }
        if (slice_to_u64(id, 16, &sid) != 0 || slice_to_i64(until, &t) != 0)
            continue;
        if (sid != 0 && t >= now && !v2s_was_killed(v, sid)) {
            const v2s_sess *s = v2s_find(v, sid);
            n += (size_t)add(v, sid, t);
            if (tell && v->cfg.hooks.killed != NULL)
                v->cfg.hooks.killed(v->cfg.hooks.ud, sid);
            if (tell && s != NULL && s->conn != NULL && s->state == VS_ONLINE)
                (void)v2srv_kick(v, sid, "");
        }
    }
    return n;
}

static void on_row(void *ctx, const char *key, const char *value)
{
    v2srv *v = ctx;
    char mine[sizeof KILLED_PREFIX + 16];
    unsigned i;
    for (i = 0; i < V2S_KILLED_ROWS; i++) {
        row_key(mine, sizeof mine, v->cfg.edge_id, i);
        if (strcmp(key, mine) == 0)
            v->killed_rows[i] = text_hash(value);
    }
    (void)v2s_killed_read(v, slice_cstr(value), 0);
}

void v2s_killed_load(v2srv *v)
{
    if (v->cfg.db != NULL && store_config_prefix(v->cfg.db, KILLED_PREFIX, on_row, v) != 0)
        log_warn(TE(server_v2_log_killed_not_read));
}

/* The rows as they are now: another member of the group wrote one. */
typedef struct {
    v2s_job j;
    store *db;
    buf text;
    int rc;
} read_job;

static void read_row(void *ctx, const char *key, const char *value)
{
    buf *b = ctx;
    (void)key;
    buf_puts(b, value);
    buf_putc(b, ',');
}

static void read_run(v2s_job *vj)
{
    read_job *r = (read_job *)vj;
    r->rc = store_config_prefix(r->db, KILLED_PREFIX, read_row, &r->text);
}

static void read_done(v2s_job *vj)
{
    read_job *r = (read_job *)vj;
    v2srv *v = vj->v;
    if (r->rc != 0)
        log_warn(TE(server_v2_log_killed_not_read));
    (void)v2s_killed_read(v, buf_slice(&r->text), 1);
    buf_free(&r->text);
    free(r);
    v->killed_reading = 0;
    if (v->killed_again)
        v2s_killed_again(v);
}

void v2s_killed_again(v2srv *v)
{
    read_job *r;
    if (v->cfg.db == NULL)
        return;
    v->killed_again = 1;
    if (v->killed_reading || (r = calloc(1, sizeof *r)) == NULL)
        return;
    buf_init(&r->text, 16u * V2S_KILLED_ROWS * KILLED_ROW_MAX); /* of more members than a group has */
    r->db = v->cfg.db;
    r->j.run = read_run;
    r->j.done = read_done;
    v->killed_again = 0;
    v->killed_reading = 1;
    v2s_submit(v, &r->j);
}

void v2srv_session_killed(v2srv *v, uint64_t id)
{
    v2s_sess *s = v2s_find(v, id);
    (void)v2s_killed_add(v, id);
    if (s != NULL && s->conn != NULL && s->state == VS_ONLINE)
        (void)v2srv_kick(v, id, "");
}

uint64_t v2srv_killed_at(const v2srv *v, size_t i) { return i < v->nkilled ? v->killed[i].id : 0; }

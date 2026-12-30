/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Sessions that were killed, and accounts that were changed: their resume
 * tokens are good for nothing.
 *
 * A token says what its account might do when it was made, and nobody asks the
 * store again. So whoever was thrown out must not come back with one, also not
 * after a restart: the list is kept in the store as well, as the config row
 *
 *   key    v2.killed.<edge>
 *   value  <session, hexadecimal>:<until, Unix s>, separated by commas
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
#define KILLED_TEXT_MAX (256u * 1024u) /* in the store: far more than any server throws out in two minutes */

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
#define EPOCHS_LATER 1024u

/* As long as the newest token there may be, and a minute for clocks that differ. */
static long long token_life(const v2srv *v)
{
    return (long long)v->cfg.resume_lifetime_s + V2S_TOKEN_REFRESH_MS / 1000 + 60;
}

int v2s_epoch_before(uint32_t epoch, uint32_t now) { return now - epoch - 1u < EPOCHS_LATER; }

static const v2srv_account *account_find(const v2srv *v, int cid)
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
    if (account_room(v) == 0)
        v->accounts[v->naccounts++] = *a;
    else
        log_error(TE(server_v2_log_no_memory_account), a->cid);
    v->kills++;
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

/* ---- the row in the store ------------------------------------------------------------------ */

typedef struct {
    v2s_job j;
    store *db;
    char key[sizeof KILLED_PREFIX + 8];
    buf text;
    int rc;
} save_job;

static void save_run(v2s_job *vj)
{
    save_job *s = (save_job *)vj;
    s->rc = store_config_set(s->db, s->key, s->text.p);
}

static void save_done(v2s_job *vj)
{
    save_job *s = (save_job *)vj;
    v2srv *v = vj->v;
    if (s->rc != 0)
        log_warn(TE(server_v2_log_killed_not_kept));
    buf_free(&s->text);
    free(s);
    v->killed_saving = 0;
    if (v->killed_dirty)
        v2s_killed_save(v);
}

/* One entry, at most 16 + 1 + 20 characters and a comma; of an account, 1 + 10 + 1 + 8 + 1 + 3 before the colon. */
#define ENTRY_MAX 38u
#define ACCOUNT_ENTRY_MAX 46u

void v2srv_killed_list(const v2srv *v, buf *out, size_t max)
{
    size_t half = max / 2u / ACCOUNT_ENTRY_MAX, na = v->naccounts < half ? v->naccounts : half;
    size_t n = (max - na * ACCOUNT_ENTRY_MAX) / ENTRY_MAX, i = v->nkilled > n ? v->nkilled - n : 0;
    long long now = v2s_unix_ms(v) / 1000;
    char hex[24];
    int any = 0;
    for (; i < v->nkilled; i++) {
        if (v->killed[i].until < now)
            continue;
        if (any)
            buf_putc(out, ',');
        any = 1;
        (void)v2s_putu(hex, sizeof hex, 0, v->killed[i].id, 16);
        buf_puts(out, hex);
        buf_putc(out, ':');
        buf_put_i64(out, v->killed[i].until);
    }
    for (i = v->naccounts - na; i < v->naccounts; i++) {
        const v2srv_account *a = &v->accounts[i];
        if (a->until < now)
            continue;
        if (any)
            buf_putc(out, ',');
        any = 1;
        buf_putc(out, '@');
        buf_put_i64(out, a->cid);
        buf_putc(out, '/');
        (void)v2s_putu(hex, sizeof hex, 0, a->epoch, 16);
        buf_puts(out, hex);
        buf_putc(out, '/');
        buf_put_i64(out, a->why);
        buf_putc(out, ':');
        buf_put_i64(out, a->until);
    }
}

void v2s_killed_save(v2srv *v)
{
    save_job *s;
    if (v->cfg.db == NULL)
        return; /* nothing here outlives the program */
    v->killed_dirty = 1;
    if (v->killed_saving || (s = calloc(1, sizeof *s)) == NULL)
        return;
    buf_init(&s->text, KILLED_TEXT_MAX + 1u);
    v2srv_killed_list(v, &s->text, KILLED_TEXT_MAX);
    buf_putc(&s->text, '\0');
    if (s->text.err) {
        buf_free(&s->text);
        free(s);
        log_warn(TE(server_v2_log_killed_not_kept));
        return;
    }
    s->db = v->cfg.db;
    v2s_strcpy(s->key, sizeof s->key, KILLED_PREFIX);
    (void)v2s_putu(s->key, sizeof s->key, strlen(s->key), v->cfg.edge_id, 10);
    s->j.run = save_run;
    s->j.done = save_done;
    v->killed_dirty = 0;
    v->killed_saving = 1;
    v2s_submit(v, &s->j);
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
    (void)key;
    (void)v2s_killed_read(ctx, slice_cstr(value), 0);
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
    buf_init(&r->text, 16u * KILLED_TEXT_MAX); /* of more members than a group has */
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

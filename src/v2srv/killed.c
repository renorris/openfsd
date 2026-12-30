/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Sessions that were killed: their resume tokens are good for nothing.
 *
 * A token says what its account might do when it was made, and nobody asks the
 * store again. So whoever was thrown out must not come back with one, also not
 * after a restart: the list is kept in the store as well, as the config row
 *
 *   key    v2.killed.<edge>
 *   value  <session, hexadecimal>:<until, Unix s>, separated by commas
 *
 * An entry lasts as long as the newest token of its session could. */
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "text/server.h"
#include "v2srv/internal.h"

#define KILLED_PREFIX "v2.killed."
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

/* One entry, at most 16 + 1 + 20 characters and a comma. */
#define ENTRY_MAX 38u

void v2srv_killed_list(const v2srv *v, buf *out, size_t max)
{
    size_t n = max / ENTRY_MAX, i = v->nkilled > n ? v->nkilled - n : 0;
    long long now = v2s_unix_ms(v) / 1000;
    int any = 0;
    for (; i < v->nkilled; i++) {
        char hex[24];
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
    /* As long as its newest token, and a minute for clocks that differ. */
    if (v2s_was_killed(v, id) ||
        !add(v, id, v2s_unix_ms(v) / 1000 + (long long)v->cfg.resume_lifetime_s + V2S_TOKEN_REFRESH_MS / 1000 + 60))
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

size_t v2s_killed_read(v2srv *v, slice text)
{
    long long now = v2s_unix_ms(v) / 1000;
    size_t n = 0;
    while (text.n > 0) {
        slice until = take(&text, ','), id = take(&until, ':');
        uint64_t sid;
        int64_t t;
        if (slice_to_u64(id, 16, &sid) != 0 || slice_to_i64(until, &t) != 0)
            continue;
        if (sid != 0 && t >= now && !v2s_was_killed(v, sid))
            n += (size_t)add(v, sid, t);
    }
    return n;
}

static void on_row(void *ctx, const char *key, const char *value)
{
    (void)key;
    (void)v2s_killed_read(ctx, slice_cstr(value));
}

void v2s_killed_load(v2srv *v)
{
    if (v->cfg.db != NULL && store_config_prefix(v->cfg.db, KILLED_PREFIX, on_row, v) != 0)
        log_warn(TE(server_v2_log_killed_not_read));
}

void v2srv_session_killed(v2srv *v, uint64_t id)
{
    v2s_sess *s = v2s_find(v, id);
    (void)v2s_killed_add(v, id);
    if (s != NULL && s->conn != NULL && s->state == VS_ONLINE)
        (void)v2srv_kick(v, id, "");
}

uint64_t v2srv_killed_at(const v2srv *v, size_t i) { return i < v->nkilled ? v->killed[i].id : 0; }

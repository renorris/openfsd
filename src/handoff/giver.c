/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The server that hands over. The loop thread has the connection, and does
 * what concerns the sessions; a thread per attempt has the files, and
 * decides. They share what is under `mu`: messages on their way out, and what
 * each waits for from the other. */
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "db/backup.h"
#include "db/db.h"
#include "handoff/handoff.h"
#include "handoff/wire.h"
#include "net/loop.h"
#include "text/server.h"

#include "core/thread.h" /* windows.h: after winsock2.h */

#define BUDGET ((uint64_t)16 << 20) /* bytes a second to the other one: voice goes out beside it */
#define READY_MS 10000u
#define SAVE_MS 2000                /* for the sweatbox's sessions; without them it goes on */
#define AWAY_MS 700                 /* for the clients to say that they have heard */
#define KEEP_S 180u                 /* their tokens are good for so long after quiet_s */
#define ONLINE_MS 3000              /* for the list of them to be on its way */
#define OPEN_MS 5000                /* the other one has been told: then its doors are open */
#define WAIT_EVERY_MS 3000
#define BUSY_WAIT_MS 2
#define QUEUE_MAX 48u               /* messages between the threads */

typedef struct link {
    uint32_t magic; /* first: V2SRV_HANDOFF_MAGIC */
    handoff_giver *g;
    tp_conn *conn;
    struct link *next;
} link;

typedef struct {
    uint8_t *p;
    size_t n;
} note;

enum { W_COPY = 0, W_SAVE, W_FROZEN, W_AWAY }; /* what the thread is at */
enum { R_NONE = 0, R_FAILED, R_COMMITTED };

struct handoff_giver {
    handoff_giver_config cfg;
    v2srv *v;
    link *links;    /* those that were accepted; cur is the one that counts */
    link *cur;
    int stopping, closed;
    int asked;      /* cur has asked: `ask` waits until the thread before is gone */
    ho_msg ask;
    char ask_as[HO_PLACES_MAX], ask_at[HO_ADDR_MAX];
    /* the attempt */
    int running;
    thread_t th;
    uint8_t id[HO_ID_LEN];
    uint32_t serial;
    ho_places there;
    tp_addr here;
    int saving, leaving;
    long long away_until, save_until, next_wait, frozen_at;
    /* it is decided */
    int committed, opened, told;
    long long committed_at;
    uint32_t killed_told; /* v2srv_kills when the other one last heard the list */

    mutex_t mu;     /* ---- from here on ---- */
    note q[QUEUE_MAX];
    size_t qhead, qn;
    int at;         /* W_* */
    int have, saved, ready, away, cancel;
    buf online;     /* with away: who is online */
    int drop;       /* what is in q is not to be sent */
    int decided;    /* too late to cancel */
    int result;     /* R_*: the thread is through */
    long long frozen_ms; /* how long the store stood still */
    char killed[HO_KILLED_MAX + 1];
};

/* ---- the thread ---------------------------------------------------------------------- */

static int cancelled(void *ctx)
{
    handoff_giver *g = ctx;
    int c;
    mutex_lock(&g->mu);
    c = g->cancel;
    mutex_unlock(&g->mu);
    return c;
}

/* Waits for something from the loop thread. 0, or -1: called off, or
 * `until` has come (0: never). */
static int wait_for(handoff_giver *g, const int *flag, long long until)
{
    for (;;) {
        int f, c;
        mutex_lock(&g->mu);
        f = *flag;
        c = g->cancel;
        mutex_unlock(&g->mu);
        if (c)
            return -1;
        if (f)
            return 0;
        if (until != 0 && loop_now_ms() >= until)
            return -1;
        thread_sleep_ms(1);
    }
}

static int say(handoff_giver *g, const ho_msg *m)
{
    buf b;
    buf_init(&b, TP_MAX_MESSAGE);
    if (ho_encode(&b, m) != 0) {
        buf_free(&b);
        return -1;
    }
    for (;;) {
        mutex_lock(&g->mu);
        if (g->cancel) {
            mutex_unlock(&g->mu);
            buf_free(&b);
            return -1;
        }
        if (g->qn < QUEUE_MAX) {
            note *n = &g->q[(g->qhead + g->qn++) % QUEUE_MAX];
            n->p = (uint8_t *)b.p; /* the queue's now */
            n->n = b.len;
            mutex_unlock(&g->mu);
            return 0;
        }
        mutex_unlock(&g->mu);
        thread_sleep_ms(1);
    }
}

static int say_size(handoff_giver *g, uint8_t type, uint64_t size)
{
    ho_msg m;
    memset(&m, 0, sizeof m);
    m.type = type;
    m.size = size;
    return say(g, &m);
}

/* A whole file. */
static int say_file(handoff_giver *g, FILE *f, uint64_t size)
{
    char chunk[HO_CHUNK];
    ho_msg m;
    if (say_size(g, HO_BASE, size) != 0)
        return -1;
    memset(&m, 0, sizeof m);
    m.type = HO_DATA;
    while (size > 0) {
        size_t n = size < sizeof chunk ? (size_t)size : sizeof chunk;
        if (fread(chunk, 1, n, f) != n)
            return -1;
        m.data = slice_make(chunk, n);
        if (say(g, &m) != 0)
            return -1;
        size -= n;
    }
    return 0;
}

static int on_pages(void *ctx, uint32_t block, const uint8_t *p, size_t n)
{
    ho_msg m;
    memset(&m, 0, sizeof m);
    m.type = HO_PAGES;
    m.block = block;
    m.data = slice_make((const char *)p, n);
    return say(ctx, &m);
}

static int none_of_them(void *ctx, uint32_t block, const uint8_t *p, size_t n)
{
    (void)ctx, (void)block, (void)p, (void)n;
    return 0;
}

static int copy_db(handoff_giver *g, const char *to)
{
    char err[512] = "";
    int rc = db_backup(g->cfg.db, to, cancelled, g, NULL, err, sizeof err);
    if (rc != 0 && rc != DB_BACKUP_CANCELLED)
        log_error(TE(server_handoff_log_copy_failed), err);
    return rc;
}

/* What changed since the first copy, which the other one has. */
static int say_last(handoff_giver *g, const char *base, const char *last, uint64_t base_size)
{
    FILE *a = fopen(base, "rb"), *b = fopen(last, "rb");
    uint8_t hash[32];
    uint64_t size = 0;
    ho_msg m;
    int rc = -1;
    if (a != NULL && b != NULL && ho_file_hash(b, &size, hash) == 0) {
        rewind(b);
        if (size < base_size) { /* shorter than before: all of it again */
            rc = say_file(g, b, size);
            rewind(b);
            rc = rc == 0 ? say_size(g, HO_LAST, size) : rc;
            rc = rc == 0 ? ho_pages_diff(b, b, none_of_them, NULL, &size, hash) : rc;
            rewind(b);
            rc = rc == 0 ? ho_file_hash(b, &size, hash) : rc;
        } else {
            rc = say_size(g, HO_LAST, size) == 0 ? ho_pages_diff(a, b, on_pages, g, &size, hash) : -1;
        }
    }
    if (a != NULL)
        (void)fclose(a);
    if (b != NULL)
        (void)fclose(b);
    memset(&m, 0, sizeof m);
    m.type = HO_SUM;
    m.data = slice_make((const char *)hash, sizeof hash);
    return rc == 0 ? say(g, &m) : -1;
}

static int say_base(handoff_giver *g, const char *path, uint64_t *size)
{
    FILE *f = fopen(path, "rb");
    uint8_t hash[32];
    int rc = -1;
    if (f == NULL)
        return -1;
    if (ho_file_hash(f, size, hash) == 0) {
        rewind(f);
        rc = say_file(g, f, *size);
    }
    (void)fclose(f);
    return rc;
}

static void set_at(handoff_giver *g, int at)
{
    mutex_lock(&g->mu);
    g->at = at;
    mutex_unlock(&g->mu);
}

/* The state file could not be written, or not for sure: what it said before
 * has to hold, whatever it says now. */
static void undo_state(handoff_giver *g, const ho_state *before)
{
    ho_state *st;
    if (before->state != HO_ST_NONE && ho_state_write(g->cfg.db_path, before) == 0)
        return;
    /* A write that fails mostly leaves the file as it was. Only one that says
     * that the server is elsewhere must not stay. */
    st = calloc(1, sizeof *st);
    if (st == NULL || ho_state_read(g->cfg.db_path, st) != 0 || st->state == HO_ST_MOVED)
        (void)ho_state_remove(g->cfg.db_path);
    free(st);
}

/* The clients are told that it is about to happen, now that nothing but the
 * file is left to do, and the other one hears who they are. What takes too long
 * is left out: they come back all the same, and others see them come. -1:
 * called off. */
static int part(handoff_giver *g)
{
    long long until;
    size_t at = 0;
    ho_msg m;
    int left = 1;
    if (g->cfg.quiet_s == 0)
        return 0;
    set_at(g, W_AWAY);
    if (wait_for(g, &g->away, 0) != 0)
        return -1;
    if (g->online.err || g->online.len == 0 || g->online.len > HO_ONLINE_MAX)
        return 0;
    until = loop_now_ms() + ONLINE_MS;
    if (say_size(g, HO_ONLINE, g->online.len) != 0)
        return -1;
    memset(&m, 0, sizeof m);
    m.type = HO_SESSIONS;
    while (at < g->online.len && loop_now_ms() < until) {
        size_t n = g->online.len - at < HO_CHUNK ? g->online.len - at : HO_CHUNK;
        m.data = slice_make(g->online.p + at, n);
        if (say(g, &m) != 0)
            return -1;
        at += n;
    }
    while (left && !cancelled(g)) { /* COMMIT does not go through the queue, and must not overtake it */
        mutex_lock(&g->mu);
        left = g->qn > 0;
        if (left && loop_now_ms() >= until) {
            g->drop = 1; /* the loop thread's to do: it may be sending the first */
            until = LLONG_MAX;
        }
        mutex_unlock(&g->mu);
        if (left)
            thread_sleep_ms(1);
    }
    return cancelled(g) ? -1 : 0;
}

/* From here on the store stands still. 1: handed over. */
static int decide(handoff_giver *g, const char *base, const char *last, uint64_t base_size, long long t0)
{
    ho_state *st, *before;
    int ok = 0;
    if (copy_db(g, last) != 0 || say_last(g, base, last, base_size) != 0)
        return 0;
    if (wait_for(g, &g->ready, t0 + (g->cfg.ready_ms ? g->cfg.ready_ms : READY_MS)) != 0 || part(g) != 0)
        return 0;
    st = calloc(1, sizeof *st);
    before = calloc(1, sizeof *before);
    if (st == NULL || before == NULL || ho_state_read(g->cfg.db_path, before) != 0) {
        free(st);
        free(before);
        return 0;
    }
    st->state = HO_ST_MOVED;
    if (before->state == HO_ST_TAKEN || before->state == HO_ST_PENDING)
        memcpy(st->before, before->peer, sizeof st->before);
    memcpy(st->id, g->id, sizeof st->id);
    ho_places_text(&g->there, st->peer);
    st->serial = g->serial;
    mutex_lock(&g->mu);
    memcpy(st->killed, g->killed, sizeof st->killed);
    if (!g->cancel)
        ok = g->decided = 1;
    mutex_unlock(&g->mu);
    if (ok && ho_state_write(g->cfg.db_path, st) != 0) {
        undo_state(g, before);
        ok = 0;
    }
    free(st);
    free(before);
    return ok;
}

static void giver_run(void *arg)
{
    handoff_giver *g = arg;
    char base[1024], last[1024];
    uint64_t base_size = 0;
    int ok = 0;
    long long t0 = 0;
    if (ho_path(base, sizeof base, g->cfg.db_path, ".handoff-1") == 0 &&
        ho_path(last, sizeof last, g->cfg.db_path, ".handoff-2") == 0) {
        if (copy_db(g, base) == 0 && say_base(g, base, &base_size) == 0 && wait_for(g, &g->have, 0) == 0) {
            set_at(g, W_SAVE);
            if (wait_for(g, &g->saved, 0) == 0 && store_freeze(g->cfg.db) == 0) {
                t0 = loop_now_ms();
                set_at(g, W_FROZEN);
                ok = decide(g, base, last, base_size, t0);
                if (ok)
                    store_moved_away(g->cfg.db);
                else
                    store_thaw(g->cfg.db);
            }
        }
        (void)remove(base);
        (void)remove(last);
    }
    mutex_lock(&g->mu);
    g->frozen_ms = t0 != 0 ? loop_now_ms() - t0 : 0;
    g->result = ok ? R_COMMITTED : R_FAILED;
    mutex_unlock(&g->mu);
}

/* ---- the loop thread --------------------------------------------------------------- */

static void drop_queue(handoff_giver *g)
{
    while (g->qn > 0) {
        free(g->q[g->qhead].p);
        g->qhead = (g->qhead + 1u) % QUEUE_MAX;
        g->qn--;
    }
}

static void cancel(handoff_giver *g)
{
    mutex_lock(&g->mu);
    if (g->running && !g->decided) {
        g->cancel = 1;
        drop_queue(g);
    }
    mutex_unlock(&g->mu);
}

static int send_msg(link *k, const ho_msg *m)
{
    buf b;
    int rc;
    buf_init(&b, TP_MAX_MESSAGE);
    rc = k != NULL && k->conn != NULL && ho_encode(&b, m) == 0 ? tp_conn_send_message(k->conn, b.p, b.len) : -1;
    buf_free(&b);
    return rc;
}

static void send_type(link *k, uint8_t type)
{
    ho_msg m;
    memset(&m, 0, sizeof m);
    m.type = type;
    (void)send_msg(k, &m);
}

static void send_no(link *k, uint8_t code, const char *where)
{
    ho_msg m;
    memset(&m, 0, sizeof m);
    m.type = HO_NO;
    m.code = code;
    m.as = slice_cstr(where);
    (void)send_msg(k, &m);
}

static void send_commit(handoff_giver *g)
{
    ho_msg m;
    buf b;
    buf_init(&b, HO_KILLED_MAX);
    if (g->v != NULL) {
        v2srv_killed_list(g->v, &b, HO_KILLED_MAX);
        g->killed_told = v2srv_kills(g->v);
    }
    memset(&m, 0, sizeof m);
    m.type = HO_COMMIT;
    m.data = buf_slice(&b);
    if (b.err || send_msg(g->cur, &m) != 0)
        log_warn(TE(server_handoff_log_cannot_say));
    buf_free(&b);
}

static void begin(handoff_giver *g)
{
    static const char what[] = "?";
    char as[HO_PLACES_MAX];
    if (!g->cfg.on || !g->cfg.can || g->ask.schema < DB_SCHEMA_VERSION) {
        uint8_t code = !g->cfg.on ? HO_NO_OFF : !g->cfg.can ? HO_NO_STORE : HO_NO_OLDER;
        log_warn(TE(server_handoff_log_refused), g->ask_as[0] ? g->ask_as : what,
                 code == HO_NO_OFF     ? TE(server_handoff_log_why_off)
                 : code == HO_NO_STORE ? TE(server_handoff_log_why_store)
                                       : TE(server_handoff_log_why_older));
        send_no(g->cur, code, "");
        return;
    }
    if (g->stopping || ho_places_parse(slice_cstr(g->ask_as), &g->there) != 0) {
        send_no(g->cur, HO_NO_BUSY, "");
        return;
    }
    if (ho_addr_parse(slice_cstr(g->ask_at), &g->here) != 0)
        g->here = g->there.a[0]; /* only the key in that entry counts */
    memcpy(g->id, g->ask.id, sizeof g->id);
    g->serial = g->ask.serial;
    g->saving = 0;
    g->next_wait = loop_now_ms() + WAIT_EVERY_MS;
    drop_queue(g);
    g->at = W_COPY;
    g->have = g->saved = g->ready = g->away = g->cancel = g->decided = g->drop = g->leaving = 0;
    buf_free(&g->online);
    buf_init(&g->online, HO_ONLINE_MAX);
    g->result = R_NONE;
    g->killed[0] = '\0';
    ho_places_text(&g->there, as);
    if (thread_start(&g->th, giver_run, g) != 0) {
        send_no(g->cur, HO_NO_BUSY, "");
        return;
    }
    g->running = 1;
    log_info(TE(server_handoff_log_begins), as);
}

static void answer(handoff_giver *g)
{
    g->asked = 0;
    if (g->committed) {
        if (g->ask.want == HO_RESUME && memcmp(g->ask.id, g->id, sizeof g->id) == 0) {
            send_commit(g);
        } else {
            char to[HO_PLACES_MAX];
            ho_places_text(&g->there, to);
            send_no(g->cur, HO_NO_MOVED, to);
        }
    } else if (g->ask.want == HO_RESUME) {
        send_type(g->cur, HO_BACK); /* whatever it was, it came to nothing */
    } else {
        begin(g);
    }
}

static void take_text(char *out, size_t cap, slice s)
{
    if (s.n >= cap)
        s.n = 0;
    if (s.n > 0) /* an empty one may have no address */
        memcpy(out, s.p, s.n);
    out[s.n] = '\0';
}

static void on_message(link *k, const uint8_t *p, size_t n)
{
    handoff_giver *g = k->g;
    ho_msg m;
    if (ho_decode(p, n, &m) != 0)
        return;
    if (m.type == HO_ASK) {
        /* The newest that asks is the one: it knows best whether another
         * attempt of its is still alive. */
        link *before = g->cur != k ? g->cur : NULL;
        cancel(g);
        g->cur = k;
        g->ask = m;
        take_text(g->ask_as, sizeof g->ask_as, m.as);
        take_text(g->ask_at, sizeof g->ask_at, m.at);
        g->asked = 1; /* step answers */
        if (before != NULL && before->conn != NULL)
            tp_conn_close(before->conn, TP_CLOSE_NORMAL, "");
        return;
    }
    if (k != g->cur)
        return;
    mutex_lock(&g->mu);
    if (m.type == HO_HAVE)
        g->have = 1;
    if (m.type == HO_READY && !g->ready) {
        buf b;
        buf_init(&b, HO_KILLED_MAX);
        v2srv_killed_list(g->v, &b, HO_KILLED_MAX);
        if (!b.err)
            take_text(g->killed, sizeof g->killed, buf_slice(&b));
        buf_free(&b);
        g->ready = 1;
    }
    mutex_unlock(&g->mu);
    if (m.type == HO_OPEN && g->committed)
        g->opened = 1;
}

static int on_accept(void *ud, const tp_accept_info *info, uint8_t *reply, size_t cap, size_t *reply_len, void **user)
{
    handoff_giver *g = ud;
    link *k;
    (void)reply, (void)cap, (void)reply_len;
    if (ho_is_hello(info->payload, info->len) == 0)
        return -2;
    if (g->closed)
        return -1;
    if (!crypto_ct_equal(info->remote_static, g->cfg.pub, 32)) {
        log_warn(TE(server_handoff_log_wrong_key));
        return -1;
    }
    k = calloc(1, sizeof *k);
    if (k == NULL)
        return -1;
    k->magic = V2SRV_HANDOFF_MAGIC;
    k->g = g;
    k->next = g->links;
    g->links = k;
    *user = k;
    return 0;
}

static void on_event(void *ud, const tp_event *ev)
{
    handoff_giver *g = ud;
    link *k = ev->user, **at;
    switch (ev->type) {
    case TP_EV_ESTABLISHED:
        k->conn = ev->conn;
        tp_conn_set_budget(k->conn, BUDGET);
        break;
    case TP_EV_MESSAGE: on_message(k, ev->data, ev->len); break;
    case TP_EV_CLOSED:
        for (at = &g->links; *at != NULL && *at != k; at = &(*at)->next)
            ;
        if (*at != NULL)
            *at = k->next;
        if (g->cur == k) {
            g->cur = NULL;
            g->asked = 0;
            cancel(g);
        }
        free(k);
        break;
    default: break;
    }
}

static void tell_clients(handoff_giver *g)
{
    buf b;
    char to[HO_PLACES_MAX];
    ho_places_text(&g->there, to);
    buf_init(&b, V2_MSG_MAX);
    if (ho_edge_list(&b, g->serial, g->cfg.edge_id, g->cfg.pub, &g->here, &g->there) == 0)
        v2srv_set_edge_list(g->v, (const uint8_t *)b.p, b.len);
    buf_free(&b);
    g->told = 1;
    log_info(TE(server_handoff_log_clients_sent), to, (unsigned long)v2srv_clients(g->v));
}

/* The thread has ended. */
static void finished(handoff_giver *g, long long now)
{
    char to[HO_PLACES_MAX];
    thread_join(g->th);
    g->running = 0;
    ho_places_text(&g->there, to);
    if (g->result == R_COMMITTED) {
        g->committed = 1;
        g->committed_at = now;
        log_info(TE(server_handoff_log_handed_over), to, g->frozen_ms);
        send_commit(g);
        return;
    }
    drop_queue(g);
    if (v2srv_away_kind(g->v) == V2_AWAY_MOVE) /* and not because it is stopped now */
        v2srv_away(g->v, V2_AWAY_STAYS, 0, 0); /* its clients go on here */
    if (!g->asked) /* else the answer to that comes next */
        send_type(g->cur, HO_BACK);
    if (g->frozen_ms > 0)
        log_warn(TE(server_handoff_log_came_to_nothing_frozen), to, g->frozen_ms);
    else
        log_warn(TE(server_handoff_log_came_to_nothing), to);
}

/* As much as the connection takes. Only this thread takes messages out, so
 * the first one stays where it is while it is sent. */
static void send_queue(handoff_giver *g)
{
    while (g->cur != NULL && g->cur->conn != NULL) {
        note n;
        mutex_lock(&g->mu);
        n = g->q[g->qhead];
        n.n = g->qn > 0 ? n.n : 0;
        mutex_unlock(&g->mu);
        if (n.n == 0 || tp_conn_send_message(g->cur->conn, n.p, n.n) != 0)
            return;
        mutex_lock(&g->mu);
        g->qhead = (g->qhead + 1u) % QUEUE_MAX;
        g->qn--;
        mutex_unlock(&g->mu);
        free(n.p);
    }
}

void handoff_giver_step(handoff_giver *g, long long now)
{
    int at, result;
    if (g == NULL || (!g->running && !g->asked && !g->committed))
        return;
    if (g->running) {
        send_queue(g);
        mutex_lock(&g->mu);
        at = g->at;
        result = g->result;
        mutex_unlock(&g->mu);
        if (at == W_SAVE && !g->saving) {
            g->saving = 1;
            g->save_until = now + SAVE_MS;
            v2srv_save(g->v);
        }
        if (g->saving == 1 && (!v2srv_saving(g->v) || now >= g->save_until)) {
            g->saving = 2;
            mutex_lock(&g->mu);
            g->saved = 1;
            mutex_unlock(&g->mu);
        }
        if (at == W_AWAY && g->leaving == 0) {
            g->leaving = 1;
            g->away_until = now + AWAY_MS;
            v2srv_away(g->v, V2_AWAY_MOVE, g->cfg.quiet_s, g->cfg.quiet_s + KEEP_S);
        }
        if (g->leaving == 1 && (v2srv_away_done(g->v) || now >= g->away_until)) {
            g->leaving = 2;
            v2srv_sessions_put(g->v, &g->online); /* the thread waits, and does not look at it before away */
            mutex_lock(&g->mu);
            g->away = 1;
            mutex_unlock(&g->mu);
        }
        mutex_lock(&g->mu);
        if (g->drop)
            drop_queue(g);
        mutex_unlock(&g->mu);
        if (now >= g->next_wait) {
            g->next_wait = now + WAIT_EVERY_MS;
            send_type(g->cur, HO_WAIT);
        }
        if (result != R_NONE)
            finished(g, now);
    }
    if (g->asked && !g->running)
        answer(g);
    if (g->committed && !g->told && (g->opened || now - g->committed_at >= OPEN_MS))
        tell_clients(g);
    if (g->committed && g->cur != NULL && v2srv_kills(g->v) != g->killed_told)
        send_commit(g); /* thrown out here while the clients leave: not to come back there */
}

int handoff_giver_wait_ms(const handoff_giver *g, int wait)
{
    if (g == NULL || (!g->running && !g->asked && (!g->committed || g->told)))
        return wait;
    return wait < 0 || wait > BUSY_WAIT_MS ? BUSY_WAIT_MS : wait;
}

int handoff_giver_committed(const handoff_giver *g) { return g != NULL && g->committed; }
int handoff_giver_moved(const handoff_giver *g) { return g != NULL && g->told; }

int handoff_giver_settled(const handoff_giver *g)
{
    return g->cur == NULL || g->cur->conn == NULL ||
           (tp_conn_stream_pending(g->cur->conn) == 0 && v2srv_kills(g->v) == g->killed_told);
}

/* ---- its life ------------------------------------------------------------------------- */

handoff_giver *handoff_giver_new(const handoff_giver_config *cfg)
{
    handoff_giver *g = calloc(1, sizeof *g);
    if (g == NULL)
        return NULL;
    g->cfg = *cfg;
    if (cfg->on && cfg->can && store_freeze_prepare(cfg->db) != 0) {
        free(g);
        return NULL;
    }
    mutex_init(&g->mu);
    return g;
}

void handoff_giver_hooks(handoff_giver *g, v2srv_handoff *h)
{
    h->ud = g;
    h->accept = on_accept;
    h->event = on_event;
}

void handoff_giver_attach(handoff_giver *g, v2srv *v) { g->v = v; }

void handoff_giver_stop(handoff_giver *g)
{
    if (g->stopping)
        return;
    g->stopping = 1;
    cancel(g);
    if (g->running)
        finished(g, loop_now_ms()); /* if it was decided, it is: the file says so */
}

void handoff_giver_close(handoff_giver *g)
{
    link *k, *next;
    if (g == NULL || g->closed)
        return;
    handoff_giver_stop(g);
    g->closed = 1;
    for (k = g->links; k != NULL; k = next) {
        next = k->next;
        if (k->conn != NULL)
            tp_conn_close(k->conn, TP_CLOSE_NORMAL, ""); /* takes it out of the list */
    }
    g->v = NULL;
}

void handoff_giver_free(handoff_giver *g)
{
    link *k;
    if (g == NULL)
        return;
    handoff_giver_close(g);
    drop_queue(g);
    buf_free(&g->online);
    while ((k = g->links) != NULL) { /* they were still half open */
        g->links = k->next;
        free(k);
    }
    mutex_destroy(&g->mu);
    free(g);
}

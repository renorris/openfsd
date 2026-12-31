/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The server that takes over. A thread of its own has the connection and the
 * files, from before there is a server until the doors are open; the main
 * thread only sets and reads the flags under `mu`. */
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "crypto/crypto.h"
#include "db/db.h"
#include "handoff/handoff.h"
#include "handoff/wire.h"
#include "net/loop.h"
#include "net/svc.h"
#include "net/udp.h"
#include "text/server.h"
#include "transport/driver.h"

#include "core/thread.h" /* windows.h: after winsock2.h */

#define RETRY_MIN_MS 500
#define RETRY_MAX_MS 15000
#define SILENT_MS 20000 /* it says WAIT every few seconds */
#define LINGER_MS 10000 /* as long as the other one is there: it may still throw somebody out */
#define QUIT_MS 1000
#define NOTE_MS 1000    /* the state file could not be written: once more after this */
#define TICK_MS 2       /* while the main thread could want something */

enum {
    S_NONE = 0, /* there is no copy yet, or half of one */
    S_COPY,     /* the first copy is here */
    S_UNSURE,   /* the database is in its place since an earlier run, which did not hear what became of it */
    S_PLACED,   /* the database is in its place */
    S_ASKED,    /* READY was said */
    S_OURS,     /* COMMIT */
    S_BACK,     /* it was for nothing */
    S_FAILED
};

struct handoff_taker {
    handoff_taker_config cfg;
    char db[1024], incoming[1024], from[HO_ADDR_MAX + 256], as[HO_PLACES_MAX];
    int aside;      /* the database there was handed over once: it makes way */
    char was[HO_PLACES_MAX + 256]; /* and to whom, "": there was none */
    thread_t th;
    int started;
    /* the thread's */
    loop *l;
    tp_endpoint *ep;
    tp_driver *drv;
    tp_conn *conn;
    int up, said_waiting;
    tp_peer peer;
    char at[HO_ADDR_MAX];
    int s;          /* S_* */
    uint8_t id[HO_ID_LEN];
    FILE *f;
    uint64_t want, got, last;
    long long heard, retry_at, retry_ms, linger;
    int noted;      /* the state file says TAKEN */
    long long note_at;
    buf online;     /* who is online there; the main thread's from S_OURS on */
    uint64_t online_size;
    long long online_at; /* when it began to come */

    mutex_t mu;     /* ---- from here on ---- */
    int shown;      /* s, for the main thread */
    int fetched;    /* the main thread has the database now */
    int quit, ready, open_done;
    int news;       /* killed came, or came anew, and the main thread has not seen it */
    char killed[HO_KILLED_MAX + 1];
    /* the main thread's */
    char killed_seen[HO_KILLED_MAX + 1];
};

static void show(handoff_taker *t, int s)
{
    t->s = s;
    mutex_lock(&t->mu);
    t->shown = s;
    mutex_unlock(&t->mu);
}

/* The copy is void. 1: nobody has it yet. 0: the main thread does. */
static int withdraw(handoff_taker *t)
{
    int f;
    mutex_lock(&t->mu);
    f = t->fetched;
    t->shown = f ? S_BACK : S_NONE;
    mutex_unlock(&t->mu);
    return !f;
}

static int flag(handoff_taker *t, const int *f)
{
    int v;
    mutex_lock(&t->mu);
    v = *f;
    mutex_unlock(&t->mu);
    return v;
}

/* ---- files ---------------------------------------------------------------------------- */

static int exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f != NULL)
        (void)fclose(f);
    return f != NULL;
}

/* SQLite takes these for a part of whatever database is beside them. */
static const char *const parts[] = {"-wal", "-journal", "-shm"};
#define PARTS (sizeof parts / sizeof parts[0])

static int remove_parts(const char *db)
{
    char path[1040];
    size_t i;
    int rc = 0;
    for (i = 0; i < PARTS; i++)
        if (ho_path(path, sizeof path, db, parts[i]) != 0 || file_erase(path) != 0)
            rc = -1;
    return rc;
}

/* The database last: while it is there, the state file still means it. */
static int remove_db(const char *db) { return remove_parts(db) == 0 && file_erase(db) == 0 ? 0 : -1; }

/* A database that was handed over makes way. After a crash in the middle of
 * this it goes on where it was. */
static int move_aside(const char *db)
{
    char to[1040], from[1040], part[1048];
    size_t i;
    if (ho_path(to, sizeof to, db, ".moved") != 0)
        return -1;
    if (exists(db) && (remove_db(to) != 0 || file_replace(db, to) != 0))
        return -1;
    for (i = 0; i < PARTS; i++)
        if (ho_path(from, sizeof from, db, parts[i]) != 0 || ho_path(part, sizeof part, to, parts[i]) != 0 ||
            (exists(from) && file_replace(from, part) != 0))
            return -1;
    return 0;
}

static void drop_copy(handoff_taker *t)
{
    if (t->f != NULL)
        (void)fclose(t->f);
    t->f = NULL;
    (void)remove(t->incoming);
}

static int write_state(handoff_taker *t, int state)
{
    ho_state *st = calloc(1, sizeof *st);
    int rc = -1;
    if (st != NULL) {
        st->state = state;
        memcpy(st->id, t->id, sizeof st->id);
        if (state == HO_ST_MOVED) {
            memcpy(st->peer, t->was, sizeof st->peer);
        } else {
            memcpy(st->peer, t->from, strlen(t->from) + 1u);
            if (state == HO_ST_PENDING)
                memcpy(st->before, t->was, sizeof st->before);
            if (state == HO_ST_TAKEN) /* only this thread writes killed */
                memcpy(st->killed, t->killed, sizeof st->killed);
        }
        rc = ho_state_write(t->db, st);
    }
    free(st);
    return rc;
}

/* A copy that is ours to throw away: the state file says that it never served.
 * Then everything is as it was before the copy came. */
static void discard(handoff_taker *t)
{
    if (remove_db(t->db) != 0)
        log_error(TE(server_handoff_log_cannot_write), t->db);
    else if (t->was[0] != '\0')
        (void)write_state(t, HO_ST_MOVED);
    else
        (void)ho_state_remove(t->db);
    t->aside = t->was[0] != '\0';
}

/* The whole copy is there: check it and put it where the server looks. */
static int place(handoff_taker *t, slice sum)
{
    uint8_t hash[32];
    uint64_t size = 0;
    int ok;
    (void)fflush(t->f);
    rewind(t->f);
    ok = ho_file_hash(t->f, &size, hash) == 0 && size == t->last && sum.n == 32u && memcmp(hash, sum.p, 32) == 0;
    if (!ok) {
        log_error(TE(server_handoff_log_bad_copy));
        return -1;
    }
    ok = file_sync(t->f) == 0;
    ok = fclose(t->f) == 0 && ok;
    t->f = NULL;
    if (ok && t->aside)
        ok = move_aside(t->db) == 0;
    /* What is beside it now would become a part of the copy. */
    if (!ok || remove_parts(t->db) != 0 || write_state(t, HO_ST_PENDING) != 0 ||
        file_replace(t->incoming, t->db) != 0) {
        log_error(TE(server_handoff_log_cannot_write), t->db);
        return -1;
    }
    return 0;
}

/* ---- the connection ---------------------------------------------------------------- */

static int say(handoff_taker *t, const ho_msg *m)
{
    buf b;
    int rc;
    buf_init(&b, TP_MAX_MESSAGE);
    rc = t->conn != NULL && ho_encode(&b, m) == 0 ? tp_conn_send_message(t->conn, b.p, b.len) : -1;
    buf_free(&b);
    return rc;
}

static void say_type(handoff_taker *t, uint8_t type)
{
    ho_msg m;
    memset(&m, 0, sizeof m);
    m.type = type;
    (void)say(t, &m);
}

static void ask(handoff_taker *t)
{
    ho_msg m;
    memset(&m, 0, sizeof m);
    m.type = HO_ASK;
    m.want = t->s >= S_UNSURE ? HO_RESUME : HO_BEGIN;
    if (m.want == HO_BEGIN) {
        drop_copy(t);
        show(t, S_NONE);
        t->want = t->got = t->last = 0;
        if (crypto_random(t->id, sizeof t->id) != 0)
            return;
    }
    memcpy(m.id, t->id, sizeof m.id);
    m.schema = DB_SCHEMA_VERSION;
    /* Clients take a list with a higher number than the last. One that this
     * server might make later, for edges of its own, is higher still. */
    m.serial = (uint32_t)(loop_unix_us() / 1000000) - 1u;
    m.as = slice_cstr(t->as);
    m.at = slice_cstr(t->at);
    (void)say(t, &m);
}

/* This connection is over; another try in a while. */
static void again(handoff_taker *t, long long now)
{
    tp_conn *c = t->conn;
    t->conn = NULL;
    t->up = 0;
    if (c != NULL) {
        tp_conn_set_user(c, NULL);
        tp_conn_close(c, TP_CLOSE_NORMAL, "");
    }
    t->retry_at = now + t->retry_ms;
    t->retry_ms = t->retry_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : t->retry_ms * 2;
}

static const char *why(int code)
{
    switch (code) {
    case HO_NO_OFF: return TE(server_handoff_log_why_off);
    case HO_NO_STORE: return TE(server_handoff_log_why_store);
    case HO_NO_OLDER: return TE(server_handoff_log_why_older);
    case HO_NO_VERSION: return TE(server_handoff_log_why_version);
    default: return TE(server_handoff_log_why_busy);
    }
}

static void on_pages(handoff_taker *t, const ho_msg *m)
{
    uint64_t at = (uint64_t)m->block * HO_BLOCK;
    /* Beyond the end nothing can be, also not after a gap: blocks come in order. */
    if (t->f == NULL || t->s != S_COPY || at + m->data.n > t->last || at > t->got ||
        file_seek(t->f, at) != 0 || fwrite(m->data.p, 1, m->data.n, t->f) != m->data.n) {
        t->got = 0; /* the sum will tell */
        return;
    }
    if (at + m->data.n > t->got)
        t->got = at + m->data.n;
}

static void on_message(handoff_taker *t, const uint8_t *p, size_t n)
{
    ho_msg m;
    long long now = loop_now_ms();
    if (ho_decode(p, n, &m) != 0)
        return;
    t->heard = now;
    switch (m.type) {
    case HO_BASE:
        if (t->s >= S_UNSURE)
            break;
        drop_copy(t);
        show(t, S_NONE);
        t->want = m.size;
        t->got = 0;
        t->f = fopen(t->incoming, "w+b");
        if (t->f == NULL) {
            log_error(TE(server_handoff_log_cannot_write), t->incoming);
            show(t, S_FAILED);
        }
        break;
    case HO_DATA:
        if (t->f == NULL || t->s != S_NONE || t->got + m.data.n > t->want)
            break;
        if (fwrite(m.data.p, 1, m.data.n, t->f) != m.data.n) {
            log_error(TE(server_handoff_log_cannot_write), t->incoming);
            show(t, S_FAILED);
            break;
        }
        t->got += m.data.n;
        if (t->got == t->want) {
            (void)fflush(t->f);
            show(t, S_COPY);
            say_type(t, HO_HAVE);
        }
        break;
    case HO_LAST:
        if (t->s == S_COPY)
            t->last = m.size;
        break;
    case HO_PAGES: on_pages(t, &m); break;
    case HO_SUM:
        if (t->s != S_COPY || t->f == NULL)
            break;
        if (place(t, m.data) != 0) {
            again(t, now);
            break;
        }
        show(t, S_PLACED);
        break;
    case HO_ONLINE:
        if (t->s == S_OURS)
            break;
        buf_free(&t->online);
        buf_init(&t->online, HO_ONLINE_MAX);
        t->online_size = m.size;
        t->online_at = loop_now_ms();
        break;
    case HO_SESSIONS:
        if (t->s != S_OURS && t->online.len + m.data.n <= t->online_size)
            buf_put(&t->online, m.data.p, m.data.n);
        break;
    case HO_COMMIT: /* and once more, when somebody was thrown out there since */
        if (t->s != S_UNSURE && t->s != S_PLACED && t->s != S_ASKED && t->s != S_OURS)
            break;
        mutex_lock(&t->mu);
        if (m.data.n < sizeof t->killed && (m.data.n == 0 || memchr(m.data.p, '\0', m.data.n) == NULL)) {
            if (m.data.n > 0)
                memcpy(t->killed, m.data.p, m.data.n);
            t->killed[m.data.n] = '\0';
            t->news = 1;
        }
        mutex_unlock(&t->mu);
        if (t->s != S_OURS) {
            /* Before anybody is served: a copy that was is never thrown away. */
            t->noted = write_state(t, HO_ST_TAKEN) == 0;
            t->note_at = now + NOTE_MS;
            show(t, S_OURS);
        }
        break;
    case HO_BACK:
    case HO_NO:
        if (t->s == S_OURS)
            break;
        if (m.type == HO_NO && m.code == HO_NO_MOVED) {
            char to[HO_PLACES_MAX] = "";
            if (m.as.n > 0 && m.as.n < sizeof to)
                memcpy(to, m.as.p, m.as.n);
            to[m.as.n < sizeof to ? m.as.n : 0] = '\0';
            log_error(TE(server_handoff_log_moved_elsewhere), t->from, to);
            show(t, S_FAILED);
        } else if (m.type == HO_NO && m.code != HO_NO_BUSY) {
            log_error(TE(server_handoff_log_not_from), t->from, why(m.code));
            show(t, S_FAILED);
        } else {
            log_warn(TE(server_handoff_log_once_more), t->from);
            if (!withdraw(t)) {
                t->s = S_BACK; /* a server runs on that copy: the main thread has to end it first */
                break;
            }
            if (t->s >= S_UNSURE)
                discard(t);
            t->s = S_NONE;
            again(t, now);
        }
        break;
    default: break;
    }
}

static void on_event(void *ud, const tp_event *ev)
{
    handoff_taker *t = ud;
    if (ev->user == NULL)
        return; /* one that is given up */
    switch (ev->type) {
    case TP_EV_ESTABLISHED:
        t->up = 1;
        t->said_waiting = 0;
        t->heard = loop_now_ms();
        ask(t);
        break;
    case TP_EV_MESSAGE: on_message(t, ev->data, ev->len); break;
    case TP_EV_FAILOVER: t->up = 0; break; /* it tries the same address again, and asks anew */
    case TP_EV_CLOSED:
        t->conn = NULL;
        t->up = 0;
        if (t->retry_at < loop_now_ms())
            again(t, loop_now_ms());
        break;
    default: break;
    }
}

static int quitting(void *ud)
{
    handoff_taker *t = ud;
    return flag(t, &t->quit);
}

static void connect_now(handoff_taker *t, long long now)
{
    uint8_t hello[HO_HELLO_LEN];
    udp_addr ua;
    ho_hello(hello);
    t->retry_at = 0;
    if (t->as[0] == '\0') {
        if (t->cfg.find_as(t->cfg.find_ud, quitting, t, t->as, sizeof t->as) != 0) {
            t->as[0] = '\0';
            again(t, loop_now_ms());
            return;
        }
        now = loop_now_ms();
    }
    if (t->peer.addr.family == 0) {
        /* HOST may be a name, which blocks: this thread has nothing else to do. */
        char host[256];
        const char *colon = strrchr(t->from, ':');
        size_t n = (size_t)(colon - t->from);
        int port = 0;
        (void)slice_to_int(slice_cstr(colon + 1), 1, 65535, &port);
        if (n >= 2 && t->from[0] == '[' && t->from[n - 1u] == ']') {
            memcpy(host, t->from + 1, n - 2u);
            host[n - 2u] = '\0';
        } else {
            memcpy(host, t->from, n);
            host[n] = '\0';
        }
        if (udp_resolve(&ua, host, (uint16_t)port) != 0) {
            log_warn(TE(server_handoff_log_no_address), t->from);
            again(t, now);
            return;
        }
        tp_addr_from_udp(&t->peer.addr, &ua);
        ho_addr_text(&t->peer.addr, t->at);
        memcpy(t->peer.pub, t->cfg.key.pub, 32);
    }
    t->conn = tp_endpoint_connect(t->ep, tp_driver_now(), &t->peer, 1, hello, sizeof hello, NULL, 0, t);
    if (t->conn == NULL)
        again(t, now);
}

/* ---- the thread ---------------------------------------------------------------------- */

static int setup(handoff_taker *t)
{
    tp_config tc;
    udp_sock us;
    t->l = loop_new();
    if (t->l == NULL || udp_open(&us, NULL, 0, 0) != 0)
        return -1;
    tp_config_default(&tc);
    tc.static_key = t->cfg.key;
    tc.max_conns = 4;
    tc.on_event = on_event;
    tc.ud = t;
    t->ep = tp_endpoint_new(&tc, tp_driver_now());
    crypto_wipe_mem(&tc.static_key, sizeof tc.static_key);
    t->drv = t->ep != NULL ? tp_driver_new(t->l, us, t->ep) : NULL;
    if (t->drv == NULL) {
        udp_close(&us);
        return -1;
    }
    return 0;
}

static void step(handoff_taker *t, long long now)
{
    if (t->s == S_OURS && t->linger == 0 && flag(t, &t->open_done)) {
        say_type(t, HO_OPEN);
        t->linger = now + LINGER_MS;
    }
    if (t->s == S_OURS && !t->noted && now >= t->note_at) {
        t->noted = write_state(t, HO_ST_TAKEN) == 0;
        t->note_at = now + NOTE_MS;
    }
    if (t->s == S_PLACED && t->up && flag(t, &t->ready)) {
        say_type(t, HO_READY);
        show(t, S_ASKED);
    }
    if (t->conn == NULL && t->s != S_FAILED && t->s != S_OURS && t->s != S_BACK && now >= t->retry_at)
        connect_now(t, now);
    if (t->up && t->s != S_OURS && now - t->heard > SILENT_MS)
        again(t, now);
    if (t->conn != NULL && !t->up && !t->said_waiting) {
        t->said_waiting = 1;
        log_info(TE(server_handoff_log_connecting), t->from);
    }
}

static void taker_run(void *arg)
{
    handoff_taker *t = arg;
    if (setup(t) != 0) {
        log_error(TE(server_handoff_log_no_socket));
        show(t, S_FAILED);
    }
    while (t->s != S_FAILED) {
        long long now = loop_now_ms();
        int wait, quit = flag(t, &t->quit);
        step(t, now);
        tp_driver_flush(t->drv);
        if (quit && t->linger > now + QUIT_MS)
            t->linger = now + QUIT_MS;
        if (t->linger != 0 ? (now >= t->linger || t->conn == NULL || (quit && tp_conn_stream_pending(t->conn) == 0)) &&
                                 (t->noted || quit)
                           : quit)
            break;
        wait = tp_driver_timeout_ms(t->drv);
        if (wait < 0 || wait > 100)
            wait = 100;
        if (t->s >= S_PLACED && t->linger == 0 && wait > TICK_MS)
            wait = TICK_MS;
        if (loop_run_once(t->l, wait) < 0)
            thread_sleep_ms(TICK_MS);
        tp_driver_service(t->drv);
    }
    if (t->s == S_OURS && !t->noted)
        (void)write_state(t, HO_ST_TAKEN);
    if (t->conn != NULL) {
        tp_conn *c = t->conn;
        t->conn = NULL;
        tp_conn_set_user(c, NULL);
        tp_conn_close(c, TP_CLOSE_NORMAL, "");
        (void)tp_driver_goodbye(t->drv, 100);
    }
    if (t->s < S_UNSURE || t->s == S_FAILED)
        drop_copy(t);
    tp_driver_free(t->drv);
    if (t->ep != NULL)
        tp_endpoint_free(t->ep);
    if (t->l != NULL)
        loop_free(t->l);
}

/* ---- the main thread ---------------------------------------------------------------- */

int handoff_address_ok(const char *as)
{
    ho_places p;
    return ho_places_parse(slice_cstr(as), &p) == 0;
}

/* A part of a database that is not there: it may have changes that are nowhere
 * else, so it is not ours to remove. */
static int left_over(const char *db)
{
    char path[1040];
    size_t i;
    for (i = 0; i < 2; i++) /* the third holds nothing */
        if (ho_path(path, sizeof path, db, parts[i]) == 0 && exists(path)) {
            log_error(TE(server_handoff_log_left_over), path);
            return 1;
        }
    return 0;
}

handoff_taker *handoff_taker_new(const handoff_taker_config *cfg, int *done)
{
    handoff_taker *t = calloc(1, sizeof *t);
    ho_state *st = calloc(1, sizeof *st);
    const char *colon = strrchr(cfg->from, ':');
    int port, there, ok = 0;
    *done = 0;
    if (t == NULL || st == NULL)
        goto out;
    if (colon == NULL || colon == cfg->from || strlen(cfg->from) >= 256u ||
        slice_to_int(slice_cstr(colon + 1), 1, 65535, &port) != 0) {
        log_error(TE(server_handoff_log_bad_from), cfg->from);
        goto out;
    }
    if (cfg->find_as == NULL && (!handoff_address_ok(cfg->as) || strlen(cfg->as) >= sizeof t->as)) {
        log_error(TE(server_handoff_log_bad_as), cfg->as);
        goto out;
    }
    if (ho_path(t->db, sizeof t->db - 8u, cfg->db_path, "") != 0 ||
        ho_path(t->incoming, sizeof t->incoming, cfg->db_path, ".incoming") != 0) {
        log_error(TE(server_handoff_log_cannot_write), cfg->db_path);
        goto out;
    }
    if (ho_state_read(cfg->db_path, st) != 0)
        goto out;
    there = exists(cfg->db_path);
    if (st->state == HO_ST_TAKEN && strcmp(st->peer, cfg->from) == 0 && there) {
        *done = HANDOFF_TAKEN;
        goto out;
    }
    if (st->state == HO_ST_TAKEN && there) { /* the option says something else now */
        log_error(TE(server_handoff_log_is_the_server), st->peer, cfg->db_path);
        goto out;
    }
    if (st->state == HO_ST_MOVED && strcmp(st->before, cfg->from) == 0) {
        /* The option is still there from when it took over. It has handed over
         * since, and nobody asked for the server to come back. */
        log_warn(TE(server_handoff_log_not_again), st->before, st->peer, cfg->db_path, cfg->db_path);
        *done = HANDOFF_MOVED;
        goto out;
    }
    memcpy(t->from, cfg->from, strlen(cfg->from) + 1u);
    if (st->state == HO_ST_PENDING && strcmp(st->peer, cfg->from) == 0) {
        memcpy(t->id, st->id, sizeof t->id);
        memcpy(t->was, st->before, sizeof t->was);
        t->s = t->shown = S_UNSURE;
        if (!there) { /* it never got to its place, so nobody was told that it is ready */
            discard(t);
            t->s = t->shown = S_NONE;
        }
    } else if (st->state == HO_ST_PENDING && there) { /* from another server */
        handoff_undecided(cfg->db_path, st);
        goto out;
    } else if (st->state == HO_ST_MOVED) {
        memcpy(t->was, st->peer, sizeof t->was);
        t->aside = 1;
    } else if (there) {
        log_error(TE(server_handoff_log_database_there), cfg->db_path);
        goto out;
    } else if (left_over(cfg->db_path)) {
        goto out;
    }
    t->cfg = *cfg;
    if (cfg->find_as == NULL)
        memcpy(t->as, cfg->as, strlen(cfg->as) + 1u);
    t->retry_ms = RETRY_MIN_MS;
    mutex_init(&t->mu);
    if (thread_start(&t->th, taker_run, t) != 0) {
        mutex_destroy(&t->mu);
        goto out;
    }
    t->started = ok = 1;
out:
    free(st);
    if (!ok) {
        free(t);
        t = NULL;
    }
    return t;
}

int handoff_taker_fetch(handoff_taker *t, volatile sig_atomic_t *stop)
{
    do {
        int s;
        mutex_lock(&t->mu);
        s = t->shown;
        t->fetched = s == S_PLACED || s == S_OURS;
        mutex_unlock(&t->mu);
        if (s == S_PLACED || s == S_OURS)
            return 0;
        if (s == S_FAILED)
            return -1;
        (void)svc_watchdog(loop_now_ms());
        thread_sleep_ms(TICK_MS);
    } while (!*stop);
    return -1;
}

void handoff_taker_ready(handoff_taker *t)
{
    mutex_lock(&t->mu);
    t->ready = 1;
    mutex_unlock(&t->mu);
}

int handoff_taker_poll(handoff_taker *t, slice *killed)
{
    int s;
    if (t == NULL)
        return 0;
    mutex_lock(&t->mu);
    s = t->shown;
    if (s == S_OURS && t->open_done && !t->news)
        s = S_NONE;
    if (s == S_OURS) {
        memcpy(t->killed_seen, t->killed, sizeof t->killed_seen);
        t->news = 0;
    }
    mutex_unlock(&t->mu);
    *killed = slice_cstr(t->killed_seen);
    return s == S_OURS ? (t->open_done ? 2 : 1) : (s == S_BACK || s == S_FAILED) && !t->open_done ? -1 : 0;
}

slice handoff_taker_online(const handoff_taker *t, long long *ago_ms)
{
    *ago_ms = loop_now_ms() - t->online_at;
    return t->online.err || t->online.len != t->online_size ? slice_make("", 0) : buf_slice(&t->online);
}

void handoff_taker_opened(handoff_taker *t)
{
    mutex_lock(&t->mu);
    t->open_done = 1;
    mutex_unlock(&t->mu);
    log_info(TE(server_handoff_log_taken_over), t->from);
}

int handoff_taker_wait_ms(const handoff_taker *t, int wait)
{
    /* open_done is this thread's own */
    return t == NULL || t->open_done || (wait >= 0 && wait < TICK_MS) ? wait : TICK_MS;
}

int handoff_taker_ready_cb(void *taker, text_lang lang, char *why_not, size_t cap)
{
    const handoff_taker *t = taker;
    if (t == NULL || t->open_done)
        return 1;
    text_snprintf(why_not, cap, TL(lang, server_handoff_not_ready), t->from);
    return 0;
}

void handoff_taker_free(handoff_taker *t)
{
    if (t == NULL)
        return;
    if (t->started) {
        mutex_lock(&t->mu);
        t->quit = 1; /* it says what it still has to say (OPEN) */
        mutex_unlock(&t->mu);
        thread_join(t->th);
    }
    buf_free(&t->online);
    mutex_destroy(&t->mu);
    crypto_wipe_mem(&t->cfg.key, sizeof t->cfg.key);
    free(t);
}

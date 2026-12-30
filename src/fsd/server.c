/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Connection lifecycle: accept, framing, login, auth handoff, output queues,
 * deferred close and timeouts. All on the loop thread. */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/log.h"
#include "core/text.h"
#include "fsd/internal.h" /* before core/thread.h: winsock2.h must precede windows.h */
#include "core/thread.h"
#include "proto/build.h"
#include "text/server.h"

#define IN_LIMIT (FSD_MAX_LINE * 4u)
#define READ_SLICE (64u * 1024u) /* bytes per readable callback, for fairness */
#define LISTEN_BACKLOG 1024
/* An idle output queue larger than this is given back at the next tick. */
#define OUT_IDLE_KEEP 2048u
#define CLOSE_GRACE_MS 2000

static void on_readable(loop *l, sock_t sock, unsigned ev, void *ud);
static void process_input(session *s);

void fsd_config_defaults(fsd_config *c)
{
    memset(c, 0, sizeof *c);
    c->listen_addrs[0] = ":6809";
    c->n_listen = 1;
    c->server_version = "openfsd";
    c->out_limit = 512u * 1024u;
    c->flush_ms = 25;
    c->flush_leading = 1;
    (void)fsd_tiers_parse(FSD_TIERS_DEFAULT, c->tiers, &c->n_tiers);
    c->write_threads = -1;
    c->write_batch_min = 64;
    c->login_timeout_ms = 15000;
    c->auth_timeout_ms = 60000;
    c->idle_timeout_ms = 300000;
    c->pilot_range_nm = 50.0;
    c->max_vis_range_nm = 1500.0;
    c->edge_id = 1;
    c->max_clients = 1024;
    c->max_clients_per_ip = 512; /* 300 people behind one address, some of them twice */
    c->login_burst = 10;
    c->login_per_minute = 10;
    c->auth_concurrency = 8;
    c->auth_queue = FSD_AUTH_QUEUE_DEFAULT;
    c->in_rate = 16u * 1024u;
    c->in_burst = 128u * 1024u;
}

static long long unix_now(void) { return (long long)time(NULL); }

/* ---- output ---------------------------------------------------------------- */

/* Have the session written (or closed) at the end of this loop pass. */
static void mark_dirty(session *s)
{
    if (s->dirty & SESS_URGENT)
        return;
    s->dirty |= SESS_URGENT;
    s->urgent_next = s->srv->dirty;
    s->srv->dirty = s;
}

/* Drop the bytes already sent from the front of the queue. */
static void out_compact(session *s)
{
    if (s->out_off == 0)
        return;
    memmove(s->out.p, s->out.p + s->out_off, s->out.len - s->out_off);
    s->out.len -= s->out_off;
    s->out_off = 0;
}

/* sess_append's other case: the queue must grow, or is at its limit. */
void sess_append_slow(session *s, const char *p, size_t n)
{
    /* Sent bytes stay at the front until the queue drains. Reclaim them
     * when that is cheap (at least as much sent as waiting) or when they
     * are what stands between this packet and the limit. */
    if (s->out_off && (s->out_off >= s->out.len - s->out_off || n > s->out.limit - s->out.len))
        out_compact(s);
    buf_put(&s->out, p, n);
    if (s->out.err)
        s->overflow = 1; /* closed at its next flush */
}

void sess_send(session *s, const char *p, size_t n)
{
    if (s->dead || s->overflow)
        return;
    sess_append(s, p, n);
    mark_dirty(s);
}

void sess_send_buf(session *s, const buf *b)
{
    if (b->err) {
        /* A server-built packet that did not fit: sending the truncated
         * prefix would glue the next packet onto it. */
        log_limited(&s->srv->flood_log, LOG_WARN, loop_now_ms(), TE(server_fsd_log_packet_dropped),
                    s->callsign_len ? s->callsign : s->ip);
        return;
    }
    sess_send(s, b->p, b->len);
}

void sess_error(session *s, int code, const char *param, const char *msg)
{
    buf *b = &s->srv->scratch;
    buf_reset(b);
    fsd_build_error(b, s->callsign_len ? slice_make(s->callsign, s->callsign_len) : slice_cstr("unknown"),
                    code, slice_cstr(param), slice_cstr(msg));
    sess_send_buf(s, b);
}

/* Write without blocking. Returns 0 when the queue is empty, 1 when the
 * socket takes no more, -1 on error. Sent bytes are skipped, not shifted
 * out: a slow client's backlog is never copied down on every pass. */
static int try_write(session *s)
{
    size_t left = s->out.len - s->out_off;
    if (left > s->out_peak)
        s->out_peak = left;
    while (left > 0) {
        long w = sock_send(s->sock, s->out.p + s->out_off, left);
        if (w == -1)
            return 1;
        if (w < 0)
            break;
        s->srv->st.bytes_out += (unsigned long long)w;
        s->out_off += (size_t)w;
        if ((size_t)w < left)
            return 1; /* a partial write: the socket buffer is full */
        left = 0;
    }
    s->out_off = 0;
    buf_reset(&s->out);
    return left > 0 ? -1 : 0;
}

/* Poll for reading unless out of input budget (or flushing a close), and
 * for writing while output is pending. */
static void update_events(session *s)
{
    unsigned ev = 0;
    if (s->dead)
        return;
    if (!s->read_paused && !(s->state == SESS_CLOSING && s->write_armed))
        ev |= LOOP_READ;
    if (s->write_armed)
        ev |= LOOP_WRITE;
    loop_set_events(s->srv->l, s->sock, ev);
}

/* ---- close ----------------------------------------------------------------- */

static void unregister(session *s)
{
    fsd_server *srv = s->srv;
    if (!s->registered)
        return;
    registry_remove(srv->reg, s);
    peer_ids_remove(srv, s);
    plan_logout(s);
    if (!s->is_peer) {
        srv->n_real_online--;
        if (srv->hooks.client_logout)
            srv->hooks.client_logout(srv->hooks.ud, s->id);
    }
    fsd_emit(srv, FSD_EVENT_LOGOUT, s);
    if (srv->draining || srv->stopping)
        return; /* everyone is leaving: n deletes to n clients would only cost time */
    buf_reset(&srv->scratch);
    fsd_build_delete(&srv->scratch, s->is_atc, slice_make(s->callsign, s->callsign_len), s->cid);
    route_all(srv, s, TO_ALL, srv->scratch.p, srv->scratch.len);
}

static void wait_unlink(session *s)
{
    if (!s->in_waiting)
        return;
    if (s->wait_prev)
        s->wait_prev->wait_next = s->wait_next;
    else
        s->srv->waiting = s->wait_next;
    if (s->wait_next)
        s->wait_next->wait_prev = s->wait_prev;
    s->wait_prev = s->wait_next = NULL;
    s->in_waiting = 0;
}

static void unlink_all(session *s)
{
    wait_unlink(s);
    if (s->all_prev)
        s->all_prev->all_next = s->all_next;
    else
        s->srv->all = s->all_next;
    if (s->all_next)
        s->all_next->all_prev = s->all_prev;
    s->all_prev = s->all_next = NULL;
    if (s->is_peer)
        s->srv->n_peers--;
    else
        s->srv->n_clients--;
    if (s->addr) {
        s->addr->conns--;
        s->addr = NULL;
    }
    if (s->site) {
        s->site->conns--;
        s->site = NULL;
    }
}

/* told: what the owner of a peer hears; why: the same for the log. */
static void close_now(session *s, const char *told, const char *why)
{
    if (s->dead)
        return;
    log_debug(TE(server_fsd_log_close), s->callsign_len ? s->callsign : "-", s->ip, why);
    unregister(s);
    if (s->is_peer) {
        /* No socket. Its owner hears of it unless it asked for it. */
        s->dead = 1;
        unlink_all(s);
        s->grave_next = s->srv->graveyard;
        s->srv->graveyard = s;
        if (!s->peer_quiet && s->srv->hooks.closed)
            s->srv->hooks.closed(s->srv->hooks.ud, s->peer_user, told);
        return;
    }
    if (s->out.len > s->out_off)
        (void)try_write(s); /* best effort */
    loop_remove(s->srv->l, s->sock);
    sock_close(s->sock);
    s->sock = SOCK_INVALID;
    s->dead = 1;
    unlink_all(s);
    s->grave_next = s->srv->graveyard;
    s->srv->graveyard = s;
}

void sess_close(session *s, const char *why) { close_now(s, why, why); }

void sess_close_told(session *s, text_ref why)
{
    close_now(s, text_get(s->lang, why), text_get(TEXT_ENGLISH, why));
}

static void close_after_flush(session *s, const char *told, const char *why)
{
    if (s->dead || s->state == SESS_CLOSING)
        return;
    log_debug(TE(server_fsd_log_closing), s->callsign_len ? s->callsign : "-", s->ip, why);
    if (s->is_peer && s->peer_why == NULL)
        peer_set_why(s, slice_cstr(told), 0);
    unregister(s);
    s->state = SESS_CLOSING;
    s->close_deadline_ms = loop_now_ms() + CLOSE_GRACE_MS;
    mark_dirty(s);
}

void sess_close_after_flush(session *s, text_ref why)
{
    close_after_flush(s, text_get(s->lang, why), text_get(TEXT_ENGLISH, why));
}

void sess_fail(session *s, int code, text_ref msg)
{
    sess_error(s, code, "", text_get(s->lang, msg));
    sess_close_after_flush(s, msg);
}

/* Sessions start on a cache-line boundary, so the fields a broadcast
 * touches (the head of the struct) share one line. The pointer malloc
 * returned is kept just before the session. */
static session *session_alloc(void)
{
    void *raw = calloc(1, sizeof(session) + sizeof(void *) + 63u);
    uintptr_t a;
    if (raw == NULL)
        return NULL;
    a = ((uintptr_t)raw + sizeof(void *) + 63u) & ~(uintptr_t)63u;
    ((void **)a)[-1] = raw;
    return (session *)a;
}

static void session_free(session *s)
{
    buf_free(&s->in);
    buf_free(&s->out);
    free(s->flight_plan);
    free(s->peer_why);
    free(((void **)s)[-1]);
}

/* A peer (peer.c): no socket, no input buffer, linked into `all`. */
session *sess_new_peer(fsd_server *srv)
{
    session *s = session_alloc();
    if (s == NULL)
        return NULL;
    s->srv = srv;
    s->sock = SOCK_INVALID;
    s->is_peer = 1;
    s->state = SESS_IDENT;
    s->login_at_ms = s->last_rx_ms = s->in_ms = loop_now_ms();
    buf_init(&s->out, srv->cfg.out_limit);
    s->all_next = srv->all;
    if (srv->all)
        srv->all->all_prev = s;
    srv->all = s;
    srv->n_peers++;
    return s;
}

static void handle_online(session *s, const fsd_packet *p);

/* One line a peer "sent" (peer.c), checked like a client's. */
void sess_input_line(session *s, slice line)
{
    fsd_packet pkt;
    if (s->dead || s->state != SESS_ONLINE)
        return;
    s->srv->st.lines_in++;
    s->last_rx_ms = loop_now_ms();
    if (memchr(line.p, '\r', line.n) != NULL || memchr(line.p, '\n', line.n) != NULL ||
        memchr(line.p, '\0', line.n) != NULL || line.n > FSD_MAX_LINE) {
        sess_error(s, FSD_ERR_SYNTAX, "", TL(s->lang, server_fsd_error_bad_character));
        return;
    }
    if (line.n > 0 && fsd_parse(line, &pkt) == 0)
        handle_online(s, &pkt);
}

/* ---- batched flush ----------------------------------------------------------
 *
 * A flush writes every listed session in three steps, all started from the
 * loop thread:
 *
 *   1. collect: one send_item per session (socket, unsent bytes), each
 *      session at most once;
 *   2. send: sendpool_run shares the items with the write threads and waits
 *      for all of them. Nothing else runs meanwhile, and the threads touch
 *      only the items, the sockets and the queued bytes;
 *   3. apply, back on the loop thread alone: first every result is booked
 *      (out_off), then sessions are closed or re-armed. Closing broadcasts a
 *      delete that can grow other sessions' queues, so it waits until every
 *      result is booked. */

/* Add s to the batch. 0, or -1 if the batch cannot grow: the session is
 * then listed again for the next round (writing it here could close it, and
 * a close may grow queues the batch already points into). */
static int batch_add(fsd_server *srv, size_t *n, session *s)
{
    send_item *it;
    size_t left;
    if (s->dead || (s->dirty & SESS_BATCHED))
        return 0;
    if (s->is_peer) {
        peer_drain(srv, s);
        return 0;
    }
    if (*n == srv->batch_cap) {
        size_t cap = srv->batch_cap ? srv->batch_cap * 2u : 256u;
        send_item *nb = realloc(srv->batch, cap * sizeof *nb);
        if (nb == NULL)
            return -1;
        srv->batch = nb;
        srv->batch_cap = cap;
    }
    left = s->out.len - s->out_off;
    if (left > s->out_peak)
        s->out_peak = left;
    it = &srv->batch[(*n)++];
    it->sock = s->sock;
    it->p = s->out.p + s->out_off;
    it->len = s->overflow ? 0 : left; /* an overflowed queue is dropped, not sent */
    if (it->len)
        srv->st.writes++;
    it->ud = s;
    it->sent = 0;
    it->status = SEND_DONE;
    s->dirty |= SESS_BATCHED;
    return 0;
}

static void batch_apply(fsd_server *srv, size_t n)
{
    size_t i;
    /* Book every result before anything can queue more output. */
    for (i = 0; i < n; i++) {
        send_item *it = &srv->batch[i];
        session *s = it->ud;
        s->dirty &= (unsigned char)~SESS_BATCHED;
        if (it->len)
            s->wrote_ms = (uint32_t)srv->now_ms;
        s->out_off += it->sent;
        srv->st.bytes_out += it->sent;
        if (s->out_off == s->out.len) {
            s->out_off = 0;
            buf_reset(&s->out);
        }
    }
    for (i = 0; i < n; i++) {
        send_item *it = &srv->batch[i];
        session *s = it->ud;
        if (s->dead)
            continue;
        if (s->overflow) {
            srv->st.overflows++;
            log_limited(&srv->flood_log, LOG_WARN, loop_now_ms(), TE(server_fsd_log_queue_full),
                        s->callsign_len ? s->callsign : s->ip);
            sess_close(s, TE(server_fsd_log_closed_output_overflow));
        } else if (it->status == SEND_ERROR) {
            sess_close(s, TE(server_fsd_log_closed_write_error));
        } else if (s->out.len == s->out_off) {
            if (s->state == SESS_CLOSING) {
                sess_close(s, TE(server_fsd_log_closed_flushed));
            } else if (s->write_armed) {
                s->write_armed = 0;
                update_events(s);
            }
        } else if (it->status == SEND_FULL) {
            if (!s->write_armed) {
                s->write_armed = 1;
                update_events(s);
            }
        } else if (s->write_armed) {
            /* Everything went; what is queued now arrived from a close
             * above and waits in the lazy list. */
            s->write_armed = 0;
            update_events(s);
        }
    }
}

void fsd_server_flush(fsd_server *srv)
{
    session *s, *next, **pp;
    int rounds, lazy_due = 0, wrote = 0;
    long long t0 = 0;
    long long now = loop_time_ms(srv->l);
    unsigned was;
    srv->now_ms = now;
    if (srv->lazy == NULL && srv->dirty == NULL && srv->lead == NULL && srv->graveyard == NULL)
        return;
    was = loop_part(srv->l, LOOP_T_FSD);
    /* Broadcasts wait for the coalesced flush: the first one queued after a
     * flush starts the clock, and everything queued until it runs out goes
     * in the same write. (A leading broadcast, sess_queue, is in srv->lead
     * instead and goes in this pass.) */
    if (srv->lazy != NULL) {
        if (srv->cfg.flush_ms <= 0) {
            lazy_due = 1;
        } else {
            if (!srv->lazy_armed) {
                srv->lazy_armed = 1;
                srv->lazy_deadline_ms = now + srv->cfg.flush_ms;
            } else if (now >= srv->lazy_deadline_ms) {
                lazy_due = 1;
                metric_hist_observe(&srv->st.flush_lag, (double)(now - srv->lazy_deadline_ms) / 1000.0);
            }
        }
    }
    /* Closing a session broadcasts its delete, which can dirty others; loop
     * until quiet (bounded: each pass only adds sessions not yet flushed). */
    for (rounds = 0; (srv->dirty || srv->lead || lazy_due) && rounds < 8; rounds++) {
        session *list = srv->dirty;
        size_t n = 0;
        srv->dirty = NULL;
        for (s = list; s; s = next) {
            next = s->urgent_next;
            s->dirty &= (unsigned char)~SESS_URGENT;
            if (batch_add(srv, &n, s) != 0)
                mark_dirty(s);
        }
        list = srv->lead;
        srv->lead = NULL;
        for (s = list; s; s = next) {
            next = s->flush_next;
            s->dirty &= (unsigned char)~SESS_LEAD;
            if (!s->dead)
                srv->st.lead_writes++;
            if (batch_add(srv, &n, s) != 0)
                mark_dirty(s);
        }
        if (lazy_due) {
            list = srv->lazy;
            srv->lazy = NULL;
            srv->lazy_armed = 0;
            lazy_due = 0;
            for (s = list; s; s = next) {
                next = s->flush_next;
                s->dirty &= (unsigned char)~SESS_LAZY;
                if (batch_add(srv, &n, s) != 0)
                    mark_dirty(s);
            }
        }
        if (n > 0 && !wrote) {
            wrote = 1;
            t0 = loop_now_us();
        }
        sendpool_run(srv->sp, srv->batch, n);
        batch_apply(srv, n);
        peer_close_pending(srv);
    }
    if (wrote)
        metric_hist_observe(&srv->st.flush_time, (double)(loop_now_us() - t0) / 1e6);
    for (pp = &srv->graveyard; *pp;) {
        s = *pp;
        if (s->pending_jobs == 0 && !s->dirty) {
            *pp = s->grave_next;
            session_free(s);
        } else {
            pp = &s->grave_next;
        }
    }
    (void)loop_part(srv->l, was);
}

int fsd_server_wait_ms(const fsd_server *srv, int max_ms)
{
    long long left;
    if (srv->dirty != NULL || srv->lead != NULL)
        return 0;
    if (srv->lazy == NULL)
        return max_ms;
    if (!srv->lazy_armed)
        return 0;
    left = srv->lazy_deadline_ms - loop_now_ms();
    return left <= 0 ? 0 : left < max_ms ? (int)left : max_ms;
}

/* ---- accept ---------------------------------------------------------------- */

/* Over a connection limit: one best-effort $ER (clients show its text), then
 * close without reading. In English: there is no session, and nothing is known
 * of who connects. */
static void refuse(sock_t c, text_ref why)
{
    buf b;
    buf_init(&b, 256);
    fsd_build_error(&b, slice_cstr("unknown"), FSD_ERR_SERVER_FULL, slice_cstr(""),
                    slice_cstr(text_get(TEXT_ENGLISH, why)));
    if (!b.err)
        (void)sock_send(c, b.p, b.len);
    buf_free(&b);
    sock_close(c);
}

/* Everybody who logs in does so within a second. An address at its bound gives
 * up a connection of its own that has not after so long. */
#define STUCK_MS 2000

/* An IPv6 /48, or the address itself for IPv4. */
static addr_ent *site_of(const session *s) { return s->site != NULL ? s->site : s->addr; }

static int said_nothing(const session *s) { return s->state == SESS_IDENT && !s->got_ident && s->in.len == 0; }

/* One that has not logged in, or is about to be closed, makes room for a new
 * one. from NULL: of the /48 that has the most of them, in it of the address
 * that has the most, the one that has waited for longest. Otherwise one of
 * from's (an address or a /48): the oldest that is stuck, or if none is, the
 * oldest that has sent nothing. Never somebody whose password is being checked.
 * Costs as much as there are such connections. 1 if one was closed. */
static int make_room(fsd_server *srv, const addr_ent *from, long long now)
{
    session *s, *next, *out = NULL;
    const addr_ent *most = NULL;
    for (s = srv->waiting; s; s = next) {
        next = s->wait_next;
        if (s->state == SESS_ONLINE)
            wait_unlink(s);
        else
            s->addr->waiting = site_of(s)->waiting = 0;
    }
    for (s = srv->waiting; s; s = s->wait_next) {
        if (s->state == SESS_AUTH)
            continue;
        s->addr->waiting++;
        if (s->site != NULL)
            s->site->waiting++;
    }
    /* Newest first: so the last of equals has waited for longest, and those who
     * are stuck come after those who are not. */
    for (s = srv->waiting; s; s = s->wait_next)
        if (from == NULL && s->state != SESS_AUTH && (most == NULL || site_of(s)->waiting >= most->waiting))
            most = site_of(s);
    for (s = srv->waiting; s; s = s->wait_next) {
        if (s->state == SESS_AUTH)
            continue;
        if (from == NULL) {
            if (site_of(s) == most && (out == NULL || s->addr->waiting >= out->addr->waiting))
                out = s;
        } else if ((s->addr == from || s->site == from) &&
                   (now - s->login_at_ms >= STUCK_MS || said_nothing(s))) {
            out = s;
        }
    }
    if (out == NULL)
        return 0;
    srv->st.made_room++;
    sess_close(out, TE(server_fsd_log_closed_for_room));
    return 1;
}

/* How many connections an IPv6 /48 may have: as many as four addresses, but no
 * more than half of all, unless one address may have more than that. */
static size_t site_cap(const fsd_config *c)
{
    size_t n = FSD_PER_48 * c->max_clients_per_ip;
    if (c->max_clients != 0 && n > c->max_clients / 2u)
        n = c->max_clients / 2u;
    return n > c->max_clients_per_ip ? n : c->max_clients_per_ip;
}

static void on_accept(loop *l, sock_t ls, unsigned ev, void *ud)
{
    fsd_server *srv = ud;
    int batch;
    (void)ev;
    /* Bounded so a connect flood cannot hold the loop; poll is
     * level-triggered and calls back for the rest. */
    for (batch = 0; batch < 64; batch++) {
        char ip[64];
        unsigned char rnd[8];
        char chal[16];
        session *s;
        addr_ent *a, *site = NULL;
        char key[ADDR_KEY_MAX];
        size_t cap = srv->cfg.max_clients_per_ip;
        const addr_ent *over;
        long long now;
        int full;
        sock_t c = sock_accept(ls, ip, sizeof ip);
        if (c == SOCK_INVALID)
            return;
        now = loop_now_ms();
        srv->st.accepts++;
        a = addr_lookup(srv->addrs, ip);
        if (a != NULL)
            a->conns++; /* not idle: the next lookup leaves it alone */
        if (a != NULL && addr_site(ip, key) == 0)
            site = addr_lookup(srv->addrs, key);
        if (a != NULL)
            a->conns--;
        over = NULL;
        if (cap && a != NULL && a->conns >= cap)
            over = a;
        else if (cap && site != NULL && site->conns >= site_cap(&srv->cfg))
            over = site;
        full = srv->cfg.max_clients && srv->n_clients >= srv->cfg.max_clients;
        if (over != NULL || full)
            batch += 7; /* looking for somebody who gives way costs more */
        if (over != NULL && make_room(srv, over, now)) {
            over = NULL;
            full = 0;
        }
        if (a == NULL || (over == NULL && full && !make_room(srv, NULL, now))) {
            srv->st.refused_full++;
            log_limited_info(&srv->addr_log, loop_now_ms(), TE(server_fsd_log_refused_full), ip);
            refuse(c, TR(server_fsd_login_full));
            continue;
        }
        if (over != NULL) {
            srv->st.refused_per_ip++;
            log_limited_info(&srv->addr_log, loop_now_ms(), TE(server_fsd_log_refused_per_address), ip);
            refuse(c, TR(server_fsd_login_too_many_from_address));
            continue;
        }
        s = session_alloc();
        if (s == NULL) {
            sock_close(c);
            continue;
        }
        s->srv = srv;
        s->sock = c;
        memcpy(s->ip, ip, sizeof s->ip);
        s->state = SESS_IDENT;
        s->login_at_ms = s->last_rx_ms = s->in_ms = loop_now_ms();
        s->in_tokens = (double)srv->cfg.in_burst;
        buf_init(&s->in, IN_LIMIT);
        buf_init(&s->out, srv->cfg.out_limit);
        s->all_next = srv->all;
        if (srv->all)
            srv->all->all_prev = s;
        srv->all = s;
        srv->n_clients++;
        s->addr = a;
        a->conns++;
        s->site = site;
        if (site != NULL)
            site->conns++;
        s->in_waiting = 1;
        s->wait_next = srv->waiting;
        if (srv->waiting)
            srv->waiting->wait_prev = s;
        srv->waiting = s;
        fan_init(s->fan, now);
        if (loop_add(l, c, LOOP_READ, on_readable, s) != 0) {
            sess_close(s, TE(server_fsd_log_closed_loop_full));
            continue;
        }
        /* $DI carries a random server challenge; clients that authenticate
         * the server may answer it. */
        if (crypto_random(rnd, sizeof rnd) != 0)
            memset(rnd, 0, sizeof rnd);
        hex_encode(rnd, sizeof rnd, chal);
        s->tier_phase = (uint32_t)rnd[0] | (uint32_t)rnd[1] << 8; /* 0-65535 ms */
        buf_reset(&srv->scratch);
        fsd_build_server_ident(&srv->scratch, slice_cstr(srv->cfg.server_version), slice_make(chal, 16));
        sess_send_buf(s, &srv->scratch);
        log_debug(TE(server_fsd_log_accepted), ip);
    }
}

/* ---- login ----------------------------------------------------------------- */

typedef struct auth_job auth_job;
struct auth_job {
    gate_job g; /* the first member: the gate's job, whose first is the workers' */
    pwg_try guard;
    session *s;
    int cid;
    char secret[512];
    size_t secret_len;
    fsd_auth_result res;
};

static void auth_run(job *j)
{
    auth_job *a = (auth_job *)j; /* the gate job's first member */
    fsd_server *srv = a->s->srv; /* cfg is immutable after start */
    if (srv->cfg.auth)
        srv->cfg.auth(srv->cfg.auth_ctx, a->cid, a->secret, a->secret_len, &a->res);
    a->g.then = a->res.then;
}

static void send_server_line(session *s, slice line)
{
    fsd_server *srv = s->srv;
    buf_reset(&srv->scratch);
    fsd_build_text(&srv->scratch, slice_cstr("server"), slice_make(s->callsign, s->callsign_len), line);
    sess_send_buf(s, &srv->scratch);
}

/* One message for each line; clients show an empty one for a blank line, so
 * those are left out. */
static void send_motd(session *s)
{
    fsd_server *srv = s->srv;
    const char *motd = srv->cfg.motd ? srv->cfg.motd(srv->cfg.motd_ctx) : NULL;
    slice rest = slice_cstr(motd ? motd : ""), line;
    if (!slice_next_line(&rest, &line))
        line = slice_cstr(TL(s->lang, server_fsd_greeting));
    do
        send_server_line(s, line);
    while (slice_next_line(&rest, &line));
    if (s->max_rating >= FSD_RATING_ADMINISTRATOR && srv->cfg.admin_notice != NULL) {
        const char *n = srv->cfg.admin_notice(srv->cfg.admin_notice_ctx, s->lang);
        if (n != NULL && *n != '\0' && strchr(n, '\n') == NULL)
            send_server_line(s, slice_cstr(n));
    }
}

/* A waiting check whose session has gone is not worth running. */
static int auth_stale(gate_job *g)
{
    session *s = ((auth_job *)g)->s;
    return s->dead || s->state != SESS_AUTH;
}

/* What came of the check, for the limits on attempts. */
static void auth_settle(auth_job *a)
{
    int known = a->g.ran && (a->res.ok || !a->res.unavailable);
    pwg_done(a->s->srv->guard, &a->guard, !known ? PWG_UNCHECKED : a->res.ok ? PWG_RIGHT : PWG_WRONG, loop_now_ms());
}

/* Refused unchecked, which is not this client's fault. */
static void login_busy(session *s)
{
    fsd_server *srv = s->srv;
    srv->st.login_shed++;
    log_limited_info(&srv->busy_log, loop_now_ms(), TE(server_fsd_log_login_refused_busy), s->ip, s->callsign);
    sess_fail(s, FSD_ERR_SERVER_FULL, TR(server_fsd_login_busy));
}

/* An account that logged in more often than log_each allows. */
static void say_logins(int cid, unsigned long long more) { log_info(TE(server_fsd_log_logged_in_more), cid, more); }

static void auth_done(job *j)
{
    auth_job *a = (auth_job *)j;
    session *s = a->s;
    fsd_server *srv = s->srv;
    fsd_auth_result res = a->res;
    int ran = a->g.ran, busy = a->g.busy;
    memset(a->secret, 0, sizeof a->secret); /* a check that never ran still holds it */
    auth_settle(a);
    free(a);
    s->pending_jobs--;
    if (s->dead || s->state != SESS_AUTH)
        return;
    if (busy) {
        login_busy(s);
        return;
    }
    if (!ran)
        return;

    if (!res.ok && res.unavailable) {
        srv->st.login_fail_credentials++;
        sess_fail(s, FSD_ERR_SERVER_FULL, TR(server_fsd_login_paused));
        return;
    }
    if (!res.ok) {
        srv->st.login_fail_credentials++;
        sess_fail(s, FSD_ERR_INVALID_LOGON, TR(server_fsd_login_bad_credentials));
        return;
    }
    if (res.max_rating < FSD_RATING_OBSERVER || s->rating < FSD_RATING_OBSERVER) {
        srv->st.login_fail_rating++;
        sess_fail(s, FSD_ERR_CERTIFICATE_SUSPENDED, TR(server_fsd_login_suspended));
        return;
    }
    if (s->rating > res.max_rating) {
        srv->st.login_fail_rating++;
        sess_fail(s, FSD_ERR_REQUESTED_LEVEL_TOO_HIGH, TR(server_fsd_login_level_too_high));
        return;
    }
    s->max_rating = res.max_rating;
    s->epoch = res.epoch;
    s->id = peer_new_id(srv);
    if (!s->is_atc)
        s->range_m = srv->cfg.pilot_range_nm * METERS_PER_NM;
    switch (registry_add(srv->reg, s)) {
    case 0: break;
    case REG_ERR_IN_USE:
        srv->st.login_fail_callsign++;
        sess_fail(s, FSD_ERR_CALLSIGN_IN_USE, TR(server_fsd_login_callsign_in_use));
        return;
    default:
        sess_fail(s, FSD_ERR_SERVER_FULL, TR(server_fsd_login_no_room));
        return;
    }
    if (peer_ids_add(srv, s) != 0) {
        registry_remove(srv->reg, s);
        sess_fail(s, FSD_ERR_SERVER_FULL, TR(server_fsd_login_no_room));
        return;
    }
    s->state = SESS_ONLINE;
    srv->n_real_online++;
    srv->st.logins++;
    s->logon_unix = s->last_update_unix = unix_now();
    if (log_each_ok(&srv->login_log, s->cid, loop_now_ms(), say_logins))
        log_info(TE(server_fsd_log_logged_in), s->callsign, s->cid, s->is_atc ? "atc" : "pilot",
                 s->client_name[0] ? s->client_name : "?", s->proto_rev, s->ip);

    fsd_emit(srv, FSD_EVENT_LOGIN, s);
    if (srv->hooks.client_login) {
        fsd_online o;
        fsd_view(s, &o);
        srv->hooks.client_login(srv->hooks.ud, s->id, &o);
    }
    send_motd(s);
    buf_reset(&srv->scratch);
    if (s->is_atc)
        fsd_build_add_atc(&srv->scratch, slice_make(s->callsign, s->callsign_len), slice_cstr(s->real_name),
                          s->cid, s->rating, s->proto_rev);
    else
        fsd_build_add_pilot(&srv->scratch, slice_make(s->callsign, s->callsign_len), s->cid, s->rating,
                            s->proto_rev, s->sim_type, slice_cstr(s->real_name));
    route_all(srv, s, TO_ALL, srv->scratch.p, srv->scratch.len);
    plan_login(s); /* its stored plan, if any, relinks (after the #AP) */

    process_input(s); /* lines that arrived while authenticating */
}

static void copy_field(char *dst, size_t cap, slice v)
{
    size_t n = v.n < cap - 1u ? v.n : cap - 1u;
    memcpy(dst, v.p, n);
    dst[n] = '\0';
}

/* Like copy_field, minus control bytes: names end up in logs, the web UI
 * and packets the server builds. Bytes >= 0x80 (Latin-1/ANSI) are kept. */
static void copy_name(char *dst, size_t cap, slice v)
{
    size_t i, n = 0;
    for (i = 0; i < v.n && n < cap - 1u; i++) {
        unsigned char c = (unsigned char)v.p[i];
        if (c >= 0x20 && c != 0x7f)
            dst[n++] = (char)c;
    }
    dst[n] = '\0';
}

static void handle_ident(session *s, const fsd_packet *p)
{
    uint64_t id;
    if (p->type != FSD_CLIENT_IDENT) {
        sess_fail(s, FSD_ERR_SYNTAX, TR(server_fsd_login_no_client_ident));
        return;
    }
    s->got_ident = 1;
    copy_name(s->client_name, sizeof s->client_name, fsd_field(p, 3));
    /* Clients that support VATSIM auth send 9 fields: id(hex) in 2, challenge in 8. */
    if (p->nf >= 9) {
        if (slice_to_u64(fsd_field(p, 2), 16, &id) != 0 || id > 0xffffu) {
            sess_fail(s, FSD_ERR_SYNTAX, TR(server_fsd_login_bad_client_id));
            return;
        }
        s->client_id = (uint16_t)id;
        copy_field(s->client_challenge, sizeof s->client_challenge, fsd_field(p, 8));
    }
}

/* The limits on attempts have decided (net/pwguard.h): check the password, or
 * refuse the login. At once from handle_add, or when others from the same
 * address are done. Takes a. */
static void auth_go(pwg_try *t, int verdict)
{
    auth_job *a = (auth_job *)(void *)((char *)t - offsetof(auth_job, guard));
    session *s = a->s;
    fsd_server *srv = s->srv;
    long long now = loop_now_ms();
    if (verdict == PWG_CHECK) {
        a->g.first = t->known;
        jobgate_from(&a->g, s->ip);
        if (!auth_stale(&a->g) && jobgate_submit(srv->gate, &a->g) == JOBGATE_OK)
            return;
        pwg_done(srv->guard, t, PWG_UNCHECKED, now);
    }
    memset(a->secret, 0, sizeof a->secret);
    free(a);
    s->pending_jobs--;
    if (verdict == PWG_GONE || s->dead || s->state != SESS_AUTH)
        return;
    if (verdict == PWG_CHECK) {
        login_busy(s);
        return;
    }
    srv->st.login_rate_limited++;
    log_limited_info(&srv->addr_log, now,
                     verdict == PWG_ACCOUNT     ? TE(server_fsd_log_login_refused_guessed)
                     : verdict == PWG_TOO_OFTEN ? TE(server_fsd_log_login_refused_too_often)
                                                : TE(server_fsd_log_login_refused_attempts),
                     s->ip, s->callsign);
    sess_fail(s, FSD_ERR_SERVER_FULL,
              verdict == PWG_ACCOUNT     ? TR(server_fsd_login_guessed)
              : verdict == PWG_TOO_OFTEN ? TR(server_fsd_login_too_often)
                                         : TR(server_fsd_login_too_many_attempts));
}

static void handle_add(session *s, const fsd_packet *p)
{
    fsd_server *srv = s->srv;
    slice cs, token;
    auth_job *a;
    int ok;

    if (p->type == FSD_ADD_ATC) {
        ok = p->nf == 7 && slice_to_int(fsd_field(p, 3), 1, 2147483647, &s->cid) == 0 &&
             slice_to_int(fsd_field(p, 5), -1, 12, &s->rating) == 0 &&
             slice_to_int(fsd_field(p, 6), 0, 1000, &s->proto_rev) == 0;
        token = fsd_field(p, 4);
        if (ok)
            copy_name(s->real_name, sizeof s->real_name, fsd_field(p, 2));
        s->is_atc = 1;
    } else if (p->type == FSD_ADD_PILOT) {
        ok = p->nf == 8 && slice_to_int(fsd_field(p, 2), 1, 2147483647, &s->cid) == 0 &&
             slice_to_int(fsd_field(p, 4), -1, 12, &s->rating) == 0 &&
             slice_to_int(fsd_field(p, 5), 0, 1000, &s->proto_rev) == 0;
        if (ok && slice_to_int(fsd_field(p, 6), 0, 1000, &s->sim_type) != 0)
            s->sim_type = 0;
        token = fsd_field(p, 3);
        if (ok)
            copy_name(s->real_name, sizeof s->real_name, fsd_rest(p, 7));
    } else {
        sess_fail(s, FSD_ERR_SYNTAX, TR(server_fsd_login_no_add_packet));
        return;
    }
    if (!ok) {
        sess_fail(s, FSD_ERR_SYNTAX, TR(server_fsd_login_bad_add_packet));
        return;
    }
    /* 9 = classic (vatSys LocalHost profile), 100 = VATSIM auth, 101 = Vatsim2022. */
    if (s->proto_rev != 9 && s->proto_rev != FSD_PROTO_REV_CLASSIC && s->proto_rev != FSD_PROTO_REV_VATSIM2022) {
        sess_fail(s, FSD_ERR_INVALID_PROTOCOL_REVISION, TR(server_fsd_login_bad_revision));
        return;
    }
    cs = fsd_source(p);
    if (!fsd_callsign_valid(cs) || slice_eq_cstr(cs, FSD_DESK_CALLSIGN)) {
        sess_fail(s, FSD_ERR_CALLSIGN_INVALID, TR(server_fsd_login_callsign_invalid));
        return;
    }
    memcpy(s->callsign, cs.p, cs.n);
    s->callsign[cs.n] = '\0';
    s->callsign_len = cs.n;

    if (s->client_challenge[0]) {
        /* Unknown client ids (e.g. vPilot tower view, 0x88e5) still log in;
         * they just can't be answered if they challenge the server. */
        if (vatsim_auth_init(&s->client_auth, s->client_id, slice_cstr(s->client_challenge)) == 0)
            s->has_client_auth = 1;
        else
            log_limited(&srv->ident_log, LOG_WARN, loop_now_ms(), TE(server_fsd_log_unknown_client), (int)cs.n, cs.p,
                        (unsigned)s->client_id);
    }
    if (token.n == 0 || token.n >= sizeof a->secret) {
        srv->st.login_fail_credentials++;
        sess_fail(s, FSD_ERR_INVALID_LOGON, TR(server_fsd_login_bad_credentials));
        return;
    }
    if (srv->shed || jobgate_check(srv->gate) != JOBGATE_OK) {
        /* Overloaded, or as many password checks waiting as the workers
         * finish in a few seconds (FSD and v2 share them): refuse before
         * spending one. */
        login_busy(s);
        return;
    }
    a = calloc(1, sizeof *a);
    if (a == NULL) {
        sess_fail(s, FSD_ERR_SERVER_FULL, TR(server_fsd_login_no_room));
        return;
    }
    a->g.base.run = auth_run;
    a->g.base.done = auth_done;
    a->g.owner = srv;
    a->g.stale = auth_stale;
    a->g.then = JOBGATE_PLAIN;
    a->s = s;
    a->cid = s->cid;
    memcpy(a->secret, token.p, token.n);
    a->secret_len = token.n;
    s->state = SESS_AUTH;
    s->login_at_ms = loop_now_ms(); /* since when it waits for its check */
    s->pending_jobs++;
    a->guard.cid = s->cid;
    a->guard.lane = PWG_LANE_FSD;
    a->guard.password = !pwg_is_token(srv->guard, a->secret, a->secret_len);
    a->guard.owner = srv;
    a->guard.go = auth_go;
    ok = pwg_ask(srv->guard, &a->guard, s->ip, loop_now_ms());
    if (ok != PWG_WAIT)
        auth_go(&a->guard, ok);
}

/* ---- online packets -------------------------------------------------------- */

#define FAN_TELL_MS 10000

static size_t min_fields(fsd_type t)
{
    switch (t) {
    case FSD_PILOT_POSITION: return 9;
    case FSD_FAST_POSITION:
    case FSD_SLOW_POSITION: return 13;
    case FSD_STOPPED_POSITION: return 7;
    case FSD_ATC_POSITION: return 7;
    case FSD_FLIGHT_PLAN: return 17;
    case FSD_FP_AMENDMENT: return 18;
    case FSD_PRO_CONTROLLER:
    case FSD_METAR_REQUEST: return 4;
    case FSD_DELETE_ATC:
    case FSD_DELETE_PILOT: return 1;
    default: return 3;
    }
}

/* May this line go to the people it is for? The sender of a text hears that it
 * did not, once in a while. A peer's lines are the server's own, and whoever
 * is behind them has v2's limits. */
static int fan_ok(session *s, const fsd_packet *p)
{
    fsd_server *srv = s->srv;
    long long now = loop_now_ms();
    int kind;
    fan_verdict v = srv->cfg.in_rate && !s->is_peer ? fan_take(s->fan, p, now, &kind) : FAN_OK;
    if (v == FAN_OK)
        return 1;
    if (kind == FAN_TEXT)
        srv->st.dropped_text++;
    else
        srv->st.dropped_other++;
    if (v == FAN_CUT) {
        srv->st.floods++;
        log_limited(&srv->flood_log, LOG_WARN, now, TE(server_fsd_log_flood), s->callsign, s->cid, s->ip);
        sess_fail(s, FSD_ERR_INVALID_CONTROL, TR(server_fsd_closed_flood));
    } else if (kind == FAN_TEXT && (s->fan_told_ms == 0 || now - s->fan_told_ms >= FAN_TELL_MS)) {
        s->fan_told_ms = now;
        send_server_line(s, slice_cstr(TL(s->lang, server_fsd_too_many_lines)));
    }
    return 0;
}

static void handle_online(session *s, const fsd_packet *p)
{
    slice src;
    if (p->type == FSD_UNKNOWN) {
        sess_error(s, FSD_ERR_SYNTAX, "", TL(s->lang, server_fsd_error_unknown_packet));
        return;
    }
    src = fsd_source(p);
    if (!slice_eq(src, slice_make(s->callsign, s->callsign_len))) {
        sess_error(s, FSD_ERR_SOURCE_INVALID, s->callsign, TL(s->lang, server_fsd_error_source_invalid));
        return;
    }
    if (p->nf < min_fields(p->type)) {
        sess_error(s, FSD_ERR_SYNTAX, "", TL(s->lang, server_fsd_error_too_few_fields));
        return;
    }
    if (!fan_ok(s, p))
        return;
    handle_packet(s->srv, s, p);
}

/* Handle every complete line in p[0..n) and return the bytes they took.
 * Stops early once the session takes no more input (closed, closing, or
 * waiting for its credentials to be checked). */
static size_t process_lines(session *s, const char *p, size_t n)
{
    size_t off = 0;
    for (;;) {
        slice line;
        size_t used;
        fsd_packet pkt;
        int r;
        if (s->dead || s->state == SESS_AUTH || s->state == SESS_CLOSING || off >= n)
            break;
        r = fsd_next_line(slice_make(p + off, n - off), &line, &used);
        if (r == 0)
            break;
        if (r < 0) {
            sess_fail(s, FSD_ERR_SYNTAX, TR(server_fsd_error_line_too_long));
            break;
        }
        s->srv->st.lines_in++;
        if (line.n > 0 && line.p[line.n - 1] == '\0') /* xPilot/vPilot tolerate one trailing NUL */
            line.n--;
        if (memchr(line.p, '\r', line.n) != NULL || memchr(line.p, '\0', line.n) != NULL) {
            /* Relayed verbatim, a bare CR would split the line for clients
             * that frame on CR, letting it carry a forged packet. */
            sess_error(s, FSD_ERR_SYNTAX, "", TL(s->lang, server_fsd_error_bad_character));
        } else if (line.n > 0 && fsd_parse(line, &pkt) == 0) {
            if (s->state == SESS_IDENT) {
                if (!s->got_ident)
                    handle_ident(s, &pkt);
                else
                    handle_add(s, &pkt);
            } else {
                handle_online(s, &pkt);
            }
        }
        off += used;
    }
    return off;
}

/* The same for input carried over in the session's own buffer, dropping
 * what was handled in one move (consuming per line would shift the rest of
 * the buffer once per line). An emptied buffer is given back: most sessions
 * hold no input between reads. */
static void process_input(session *s)
{
    buf_consume(&s->in, process_lines(s, s->in.p, s->in.len));
    if (s->in.len == 0 && s->in.cap)
        buf_free(&s->in);
}

/* Input budget: a token bucket of bytes. Refilled lazily. */
static void in_refill(session *s, long long now)
{
    const fsd_config *c = &s->srv->cfg;
    if (now > s->in_ms) {
        s->in_tokens += (double)(now - s->in_ms) * (double)c->in_rate / 1000.0;
        if (s->in_tokens > (double)c->in_burst)
            s->in_tokens = (double)c->in_burst;
    }
    s->in_ms = now;
}

static void handle_ready(session *s, unsigned ev)
{
    fsd_server *srv = s->srv;
    size_t total = 0;
    long long now;
    if (ev & LOOP_WRITE) {
        mark_dirty(s);
        if (!(ev & LOOP_READ))
            return;
    }
    if (s->state == SESS_CLOSING) {
        /* Drain and ignore input while the goodbye flushes; once the peer
         * is gone there is nothing left to flush, and leaving the socket
         * registered would make poll report it on every pass. */
        char sink[512];
        long r;
        while ((r = sock_recv(s->sock, sink, sizeof sink)) > 0)
            ;
        if (r == 0 || r == -2 || (ev & LOOP_ERROR))
            sess_close(s, TE(server_fsd_log_closed_peer));
        return;
    }
    if (s->read_paused) {
        /* Only a hang-up or error is reported while paused. */
        if (ev & LOOP_ERROR)
            sess_close(s, TE(server_fsd_log_closed_throttled));
        return;
    }
    now = loop_now_ms();
    srv->now_ms = now;
    /* Read at most READ_SLICE per callback so one fast sender cannot hold
     * the loop; the loop is level-triggered and calls back for the rest.
     *
     * Reads land in the server's one read buffer and are handled there.
     * Only an incomplete last line is copied to the session, so a session
     * owns an input buffer only while a line is split across reads. */
    while (total < READ_SLICE) {
        int direct = s->in.len == 0;
        char *dst;
        long r;
        size_t want;
        if (direct) {
            dst = srv->rbuf;
            want = READ_SLICE;
        } else {
            if (buf_reserve(&s->in, 4096) != 0) {
                /* A full input buffer without a complete line. */
                sess_fail(s, FSD_ERR_SYNTAX, TR(server_fsd_error_line_too_long));
                return;
            }
            dst = s->in.p + s->in.len;
            want = s->in.cap - s->in.len;
        }
        if (srv->cfg.in_rate) {
            in_refill(s, now);
            if (s->in_tokens < 1.0) {
                s->read_paused = 1; /* resumed by fsd_server_tick */
                srv->st.in_pauses++;
                update_events(s);
                return;
            }
            if ((double)want > s->in_tokens)
                want = (size_t)s->in_tokens;
        }
        r = sock_recv(s->sock, dst, want);
        if (r > 0) {
            srv->st.bytes_in += (unsigned long long)r;
            s->in_tokens -= (double)r;
            total += (size_t)r;
            s->last_rx_ms = now;
            if (direct) {
                size_t used = process_lines(s, dst, (size_t)r);
                if (s->dead || s->state == SESS_CLOSING)
                    return;
                if (used < (size_t)r) {
                    buf_put(&s->in, dst + used, (size_t)r - used);
                    if (s->in.err) {
                        sess_fail(s, FSD_ERR_SYNTAX, TR(server_fsd_error_line_too_long));
                        return;
                    }
                }
            } else {
                s->in.len += (size_t)r;
                process_input(s);
                if (s->dead || s->state == SESS_CLOSING)
                    return;
            }
            /* A short read emptied the socket: asking again would only
             * cost a system call to hear "nothing more". After a hang-up,
             * read on to the end. */
            if ((size_t)r < want && !(ev & LOOP_ERROR))
                return;
            continue;
        }
        if (r == -1)
            return;
        sess_close(s, r == 0 ? TE(server_fsd_log_closed_peer) : TE(server_fsd_log_closed_read_error));
        return;
    }
}

static void on_readable(loop *l, sock_t sock, unsigned ev, void *ud)
{
    unsigned was = loop_part(l, LOOP_T_FSD);
    (void)sock;
    handle_ready(ud, ev);
    (void)loop_part(l, was);
}

/* ---- lifecycle ------------------------------------------------------------- */

fsd_server *fsd_server_start(const fsd_config *cfg, loop *l, workers *w, int *bound_ports)
{
    fsd_server *srv = calloc(1, sizeof *srv);
    size_t i;
    if (srv == NULL)
        return NULL;
    srv->cfg = *cfg;
    srv->lead_ms = cfg->flush_leading && cfg->flush_ms > 0 ? (uint32_t)cfg->flush_ms : 0u;
    srv->now_ms = loop_now_ms();
    srv->l = l;
    srv->w = w;
    srv->reg = registry_new();
    srv->rbuf = malloc(READ_SLICE);
    srv->gate = cfg->auth_gate;
    if (srv->gate == NULL)
        srv->gate = srv->own_gate = jobgate_new(w, cfg->auth_concurrency, cfg->auth_queue);
    srv->guard = cfg->guard;
    if (srv->guard == NULL)
        srv->guard = srv->own_guard = pwg_new_random();
    pwg_set_lane(srv->guard, PWG_LANE_FSD, cfg->login_burst, (double)cfg->login_per_minute);
    /* Room for every connection plus as many idle addresses. */
    srv->addrs = addr_table_new(cfg->max_clients ? cfg->max_clients * 2u + 1024u : 65536u);
    buf_init(&srv->scratch, FSD_MAX_LINE * 2u);
    metric_hist_init(&srv->st.flush_lag, METRIC_BUCKETS_LAG, METRIC_BUCKETS_LAG_N);
    metric_hist_init(&srv->st.flush_time, METRIC_BUCKETS_FAST, METRIC_BUCKETS_FAST_N);
    if (srv->reg == NULL || srv->addrs == NULL || srv->rbuf == NULL || srv->gate == NULL || srv->guard == NULL) {
        jobgate_free(srv->own_gate);
        pwg_free(srv->own_guard);
        registry_free(srv->reg);
        addr_table_free(srv->addrs);
        free(srv->rbuf);
        free(srv);
        return NULL;
    }
    log_info(TE(server_fsd_log_range_index), registry_kernel(srv->reg));
    if (cfg->n_tiers == 0) {
        log_info(TE(server_fsd_log_tiers_off));
    } else {
        char desc[160];
        size_t k, off = 0;
        for (k = 0; k < cfg->n_tiers && off < sizeof desc; k++) {
            int wr;
            if (k + 1 < cfg->n_tiers)
                wr = snprintf(desc + off, sizeof desc - off, "%s%g nm: %d ms", k ? ", " : "", cfg->tiers[k].max_nm,
                              cfg->tiers[k].interval_ms);
            else
                wr = snprintf(desc + off, sizeof desc - off, "%sbeyond: %d ms", k ? ", " : "", cfg->tiers[k].interval_ms);
            if (wr < 0)
                break;
            off += (size_t)wr;
        }
        log_info(TE(server_fsd_log_tiers), desc);
    }
    {
        int nw = cfg->write_threads;
        if (nw < 0) {
            unsigned cpus = thread_cpu_count();
            nw = cpus > 8u ? 7 : (int)cpus - 1;
        }
        srv->sp = sendpool_start((unsigned)nw);
        if (srv->sp == NULL) {
            fsd_server_stop(srv);
            return NULL;
        }
        sendpool_set_min_batch(srv->sp, cfg->write_batch_min);
        log_info(TE(server_fsd_log_write_threads), sendpool_max(srv->sp));
    }
    for (i = 0; i < cfg->n_listen && i < 8; i++) {
        int port = 0;
        sock_t ls = sock_listen(cfg->listen_addrs[i], LISTEN_BACKLOG, &port);
        if (ls == SOCK_INVALID || loop_add(l, ls, LOOP_READ, on_accept, srv) != 0) {
            log_error(TE(server_fsd_log_no_listen), cfg->listen_addrs[i]);
            sock_close(ls);
            fsd_server_stop(srv);
            return NULL;
        }
        srv->listeners[srv->n_listeners++] = ls;
        if (bound_ports)
            bound_ports[i] = port;
        log_info(TE(server_fsd_log_listening), cfg->listen_addrs[i], port);
    }
    return srv;
}

void fsd_server_threads_tick(fsd_server *srv, long long now_ms, unsigned busy_pct)
{
    sendpool_tick(srv->sp, now_ms, busy_pct);
}

void fsd_server_threads_rest(fsd_server *srv) { sendpool_rest(srv->sp); }

void fsd_server_tick(fsd_server *srv)
{
    long long now = loop_now_ms();
    session *s, *next;
    size_t backlog = 0, backlog_max = 0;
    log_each_end(&srv->login_log, now, 0, say_logins);
    for (s = srv->all; s; s = next) {
        next = s->all_next;
        if (!s->dead) {
            size_t q = s->out.len - s->out_off;
            backlog += q;
            if (q > backlog_max)
                backlog_max = q;
        }
        switch (s->state) {
        case SESS_IDENT:
            if (now - s->login_at_ms > srv->cfg.login_timeout_ms)
                sess_close(s, TE(server_fsd_log_closed_login_timeout));
            break;
        case SESS_AUTH:
            if (now - s->login_at_ms > srv->cfg.auth_timeout_ms)
                login_busy(s);
            break;
        case SESS_ONLINE:
            if (!s->is_peer && now - s->last_rx_ms > srv->cfg.idle_timeout_ms)
                sess_close(s, TE(server_fsd_log_closed_idle));
            break;
        case SESS_CLOSING:
            if (now > s->close_deadline_ms)
                sess_close(s, TE(server_fsd_log_closed_deadline));
            break;
        }
        if (!s->dead && s->read_paused) {
            in_refill(s, now);
            if (s->in_tokens >= 1.0) {
                s->read_paused = 0;
                update_events(s);
            }
        }
        /* An output queue sized for a burst that has passed (four times
         * what the last second needed) is given back. */
        if (!s->dead && s->out.len == 0 && s->out.cap > OUT_IDLE_KEEP && s->out.cap / 4u > s->out_peak)
            buf_free(&s->out);
        s->out_peak = 0;
    }
    plan_tick(srv);
    srv->st.backlog_bytes = backlog;
    srv->st.backlog_max_bytes = backlog_max;
    jobgate_cancel(srv->gate, srv, 0); /* checks for sessions that left meanwhile */
    addr_sweep(srv->addrs);
    fsd_server_flush(srv);
}

void fsd_server_stop(fsd_server *srv)
{
    size_t i;
    session *s;
    if (srv == NULL)
        return;
    srv->stopping = 1;
    while (srv->all)
        sess_close(srv->all, TE(server_fsd_log_closed_stopping));
    for (i = 0; i < srv->n_listeners; i++) {
        loop_remove(srv->l, srv->listeners[i]);
        sock_close(srv->listeners[i]);
    }
    log_each_end(&srv->login_log, 0, 1, say_logins);
    /* Checks that never reached a worker hold a reference to their session. */
    pwg_cancel(srv->guard, srv);
    jobgate_cancel(srv->gate, srv, 1);
    jobgate_free(srv->own_gate);
    srv->own_gate = NULL;
    pwg_free(srv->own_guard);
    srv->guard = srv->own_guard = NULL;
    for (s = srv->dirty; s; s = s->urgent_next)
        s->dirty &= (unsigned char)~SESS_URGENT;
    for (s = srv->lazy; s; s = s->flush_next)
        s->dirty &= (unsigned char)~SESS_LAZY;
    for (s = srv->lead; s; s = s->flush_next)
        s->dirty &= (unsigned char)~SESS_LEAD;
    srv->dirty = srv->lazy = srv->lead = NULL;
    fsd_server_flush(srv);
    /* Sessions still referenced by in-flight jobs are freed by the job's
     * done() through the graveyard; stop the workers before calling this. */
    registry_free(srv->reg);
    peer_ids_free(srv);
    addr_table_free(srv->addrs);
    buf_free(&srv->scratch);
    sendpool_stop(srv->sp);
    free(srv->batch);
    free(srv->rbuf);
    free(srv);
}

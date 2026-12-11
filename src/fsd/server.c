/* Connection lifecycle: accept, framing, login, auth handoff, output queues,
 * deferred close and timeouts. All on the loop thread. */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/log.h"
#include "fsd/internal.h"
#include "proto/build.h"

#define IN_LIMIT (FSD_MAX_LINE * 4u)
#define CLOSE_GRACE_MS 2000
#define DEFAULT_MOTD "Connected to openfsd"

static void on_readable(loop *l, sock_t sock, unsigned ev, void *ud);
static void process_input(session *s);

void fsd_config_defaults(fsd_config *c)
{
    memset(c, 0, sizeof *c);
    c->listen_addrs[0] = ":6809";
    c->n_listen = 1;
    c->server_version = "openfsd";
    c->out_limit = 512u * 1024u;
    c->login_timeout_ms = 15000;
    c->idle_timeout_ms = 300000;
    c->pilot_range_nm = 50.0;
    c->max_vis_range_nm = 1500.0;
}

static long long unix_now(void) { return (long long)time(NULL); }

/* ---- output ---------------------------------------------------------------- */

static void mark_dirty(session *s)
{
    if (s->dirty)
        return;
    s->dirty = 1;
    s->dirty_next = s->srv->dirty;
    s->srv->dirty = s;
}

void sess_send(session *s, const char *p, size_t n)
{
    if (s->dead || s->overflow)
        return;
    buf_put(&s->out, p, n);
    if (s->out.err)
        s->overflow = 1;
    mark_dirty(s);
}

void sess_send_buf(session *s, const buf *b)
{
    if (b->err) {
        /* A server-built packet that did not fit: sending the truncated
         * prefix would glue the next packet onto it. */
        log_warn("fsd: dropped an oversized packet for %s", s->callsign_len ? s->callsign : s->ip);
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

/* Write without blocking. Returns 0 when the queue is empty. */
static int try_write(session *s)
{
    while (s->out.len > 0) {
        long w = sock_send(s->sock, s->out.p, s->out.len);
        if (w == -1)
            return 1;
        if (w < 0) {
            buf_reset(&s->out);
            return -1;
        }
        buf_consume(&s->out, (size_t)w);
    }
    return 0;
}

/* ---- close ----------------------------------------------------------------- */

static void unregister(session *s)
{
    fsd_server *srv = s->srv;
    if (!s->registered)
        return;
    registry_remove(srv->reg, s);
    fsd_emit(srv, FSD_EVENT_LOGOUT, s);
    buf_reset(&srv->scratch);
    fsd_build_delete(&srv->scratch, s->is_atc, slice_make(s->callsign, s->callsign_len), s->cid);
    route_all(srv, s, TO_ALL, srv->scratch.p, srv->scratch.len);
}

static void unlink_all(session *s)
{
    if (s->all_prev)
        s->all_prev->all_next = s->all_next;
    else
        s->srv->all = s->all_next;
    if (s->all_next)
        s->all_next->all_prev = s->all_prev;
    s->all_prev = s->all_next = NULL;
}

void sess_close(session *s, const char *why)
{
    if (s->dead)
        return;
    log_debug("fsd: close %s (%s) %s", s->callsign_len ? s->callsign : "-", s->ip, why);
    unregister(s);
    if (s->out.len)
        (void)try_write(s); /* best effort */
    loop_remove(s->srv->l, s->sock);
    sock_close(s->sock);
    s->sock = SOCK_INVALID;
    s->dead = 1;
    unlink_all(s);
    s->grave_next = s->srv->graveyard;
    s->srv->graveyard = s;
}

void sess_close_after_flush(session *s, const char *why)
{
    if (s->dead || s->state == SESS_CLOSING)
        return;
    log_debug("fsd: closing %s (%s) %s", s->callsign_len ? s->callsign : "-", s->ip, why);
    unregister(s);
    s->state = SESS_CLOSING;
    s->close_deadline_ms = loop_now_ms() + CLOSE_GRACE_MS;
    mark_dirty(s);
}

void sess_fail(session *s, int code, const char *msg)
{
    sess_error(s, code, "", msg);
    sess_close_after_flush(s, msg);
}

static void session_free(session *s)
{
    buf_free(&s->in);
    buf_free(&s->out);
    free(s->flight_plan);
    free(s);
}

void fsd_server_flush(fsd_server *srv)
{
    session *s, *next, **pp;
    int rounds;
    /* Closing a session broadcasts its delete, which can dirty others; loop
     * until quiet (bounded: each pass only adds sessions not yet flushed). */
    for (rounds = 0; srv->dirty && rounds < 8; rounds++) {
        session *list = srv->dirty;
        srv->dirty = NULL;
        for (s = list; s; s = next) {
            int r;
            next = s->dirty_next;
            s->dirty = 0;
            if (s->dead)
                continue;
            if (s->overflow) {
                log_warn("fsd: %s output queue full, disconnecting", s->callsign_len ? s->callsign : s->ip);
                sess_close(s, "output overflow");
                continue;
            }
            r = try_write(s);
            if (r < 0) {
                sess_close(s, "write error");
            } else if (r == 0) {
                if (s->state == SESS_CLOSING) {
                    sess_close(s, "flushed");
                } else if (s->write_armed) {
                    loop_set_events(srv->l, s->sock, LOOP_READ);
                    s->write_armed = 0;
                }
            } else if (!s->write_armed) {
                loop_set_events(srv->l, s->sock, s->state == SESS_CLOSING ? LOOP_WRITE : LOOP_READ | LOOP_WRITE);
                s->write_armed = 1;
            }
        }
    }
    for (pp = &srv->graveyard; *pp;) {
        s = *pp;
        if (s->pending_jobs == 0 && !s->dirty) {
            *pp = s->grave_next;
            session_free(s);
        } else {
            pp = &s->grave_next;
        }
    }
}

/* ---- accept ---------------------------------------------------------------- */

static void on_accept(loop *l, sock_t ls, unsigned ev, void *ud)
{
    fsd_server *srv = ud;
    (void)ev;
    for (;;) {
        char ip[64];
        unsigned char rnd[8];
        char chal[16];
        session *s;
        sock_t c = sock_accept(ls, ip, sizeof ip);
        if (c == SOCK_INVALID)
            return;
        s = calloc(1, sizeof *s);
        if (s == NULL) {
            sock_close(c);
            continue;
        }
        s->srv = srv;
        s->sock = c;
        memcpy(s->ip, ip, sizeof s->ip);
        s->state = SESS_IDENT;
        s->cell = -1;
        s->login_at_ms = s->last_rx_ms = loop_now_ms();
        buf_init(&s->in, IN_LIMIT);
        buf_init(&s->out, srv->cfg.out_limit);
        s->all_next = srv->all;
        if (srv->all)
            srv->all->all_prev = s;
        srv->all = s;
        if (loop_add(l, c, LOOP_READ, on_readable, s) != 0) {
            sess_close(s, "loop full");
            continue;
        }
        /* $DI carries a random server challenge; clients that authenticate
         * the server may answer it. */
        if (crypto_random(rnd, sizeof rnd) != 0)
            memset(rnd, 0, sizeof rnd);
        hex_encode(rnd, sizeof rnd, chal);
        buf_reset(&srv->scratch);
        fsd_build_server_ident(&srv->scratch, slice_cstr(srv->cfg.server_version), slice_make(chal, 16));
        sess_send_buf(s, &srv->scratch);
        log_debug("fsd: accepted %s", ip);
    }
}

/* ---- login ----------------------------------------------------------------- */

typedef struct {
    job base;
    session *s;
    int cid;
    char secret[512];
    size_t secret_len;
    fsd_auth_result res;
} auth_job;

static void auth_run(job *j)
{
    auth_job *a = (auth_job *)j;
    fsd_server *srv = a->s->srv; /* cfg is immutable after start */
    memset(&a->res, 0, sizeof a->res);
    if (srv->cfg.auth)
        srv->cfg.auth(srv->cfg.auth_ctx, a->cid, a->secret, a->secret_len, &a->res);
    memset(a->secret, 0, sizeof a->secret);
}

static void send_motd(session *s)
{
    fsd_server *srv = s->srv;
    const char *motd = srv->cfg.motd ? srv->cfg.motd(srv->cfg.motd_ctx) : NULL;
    const char *p, *end;
    if (motd == NULL || *motd == '\0')
        motd = DEFAULT_MOTD;
    for (p = motd; *p; p = end + (*end ? 1 : 0)) {
        end = strchr(p, '\n');
        if (end == NULL)
            end = p + strlen(p);
        buf_reset(&srv->scratch);
        fsd_build_text(&srv->scratch, slice_cstr("server"), slice_make(s->callsign, s->callsign_len),
                       slice_make(p, (size_t)(end - p)));
        sess_send_buf(s, &srv->scratch);
    }
}

static void auth_done(job *j)
{
    auth_job *a = (auth_job *)j;
    session *s = a->s;
    fsd_server *srv = s->srv;
    fsd_auth_result res = a->res;
    free(a);
    s->pending_jobs--;
    if (s->dead || s->state != SESS_AUTH)
        return;

    if (!res.ok) {
        sess_fail(s, FSD_ERR_INVALID_LOGON, "Invalid CID/password");
        return;
    }
    if (res.max_rating < FSD_RATING_OBSERVER || s->rating < FSD_RATING_OBSERVER) {
        sess_fail(s, FSD_ERR_CERTIFICATE_SUSPENDED, "Certificate inactive or suspended");
        return;
    }
    if (s->rating > res.max_rating) {
        sess_fail(s, FSD_ERR_REQUESTED_LEVEL_TOO_HIGH, "Requested level too high");
        return;
    }
    s->max_rating = res.max_rating;
    if (!s->is_atc)
        s->range_m = srv->cfg.pilot_range_nm * METERS_PER_NM;
    if (registry_add(srv->reg, s) != 0) {
        sess_fail(s, FSD_ERR_CALLSIGN_IN_USE, "Callsign already in use");
        return;
    }
    s->state = SESS_ONLINE;
    s->logon_unix = s->last_update_unix = unix_now();
    log_info("fsd: %s logged in (cid %d, %s, %s, rev %d) from %s", s->callsign, s->cid,
             s->is_atc ? "atc" : "pilot", s->client_name[0] ? s->client_name : "?", s->proto_rev, s->ip);

    fsd_emit(srv, FSD_EVENT_LOGIN, s);
    send_motd(s);
    buf_reset(&srv->scratch);
    if (s->is_atc)
        fsd_build_add_atc(&srv->scratch, slice_make(s->callsign, s->callsign_len), slice_cstr(s->real_name),
                          s->cid, s->rating, s->proto_rev);
    else
        fsd_build_add_pilot(&srv->scratch, slice_make(s->callsign, s->callsign_len), s->cid, s->rating,
                            s->proto_rev, s->sim_type, slice_cstr(s->real_name));
    route_all(srv, s, TO_ALL, srv->scratch.p, srv->scratch.len);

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
        sess_fail(s, FSD_ERR_SYNTAX, "Expected client identification");
        return;
    }
    s->got_ident = 1;
    copy_name(s->client_name, sizeof s->client_name, fsd_field(p, 3));
    /* Clients that support VATSIM auth send 9 fields: id(hex) in 2, challenge in 8. */
    if (p->nf >= 9) {
        if (slice_to_u64(fsd_field(p, 2), 16, &id) != 0 || id > 0xffffu) {
            sess_fail(s, FSD_ERR_SYNTAX, "Error parsing client ID");
            return;
        }
        s->client_id = (uint16_t)id;
        copy_field(s->client_challenge, sizeof s->client_challenge, fsd_field(p, 8));
    }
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
        sess_fail(s, FSD_ERR_SYNTAX, "Expected add packet");
        return;
    }
    if (!ok) {
        sess_fail(s, FSD_ERR_SYNTAX, "Invalid add packet");
        return;
    }
    /* 9 = classic (vatSys LocalHost profile), 100 = VATSIM auth, 101 = Vatsim2022. */
    if (s->proto_rev != 9 && s->proto_rev != FSD_PROTO_REV_CLASSIC && s->proto_rev != FSD_PROTO_REV_VATSIM2022) {
        sess_fail(s, FSD_ERR_INVALID_PROTOCOL_REVISION, "Invalid protocol revision");
        return;
    }
    cs = fsd_source(p);
    if (!fsd_callsign_valid(cs)) {
        sess_fail(s, FSD_ERR_CALLSIGN_INVALID, "Callsign invalid");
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
            log_warn("fsd: %.*s uses unknown client id 0x%04x; client auth unavailable", (int)cs.n, cs.p,
                     (unsigned)s->client_id);
    }
    if (token.n == 0 || token.n >= sizeof a->secret) {
        sess_fail(s, FSD_ERR_INVALID_LOGON, "Invalid CID/password");
        return;
    }

    a = calloc(1, sizeof *a);
    if (a == NULL) {
        sess_fail(s, FSD_ERR_SERVER_FULL, "Server busy");
        return;
    }
    a->base.run = auth_run;
    a->base.done = auth_done;
    a->s = s;
    a->cid = s->cid;
    memcpy(a->secret, token.p, token.n);
    a->secret_len = token.n;
    s->state = SESS_AUTH;
    s->pending_jobs++;
    workers_submit(srv->w, &a->base);
}

/* ---- online packets -------------------------------------------------------- */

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

static void handle_online(session *s, const fsd_packet *p)
{
    slice src;
    if (p->type == FSD_UNKNOWN) {
        sess_error(s, FSD_ERR_SYNTAX, "", "Unknown packet type");
        return;
    }
    src = fsd_source(p);
    if (!slice_eq(src, slice_make(s->callsign, s->callsign_len))) {
        sess_error(s, FSD_ERR_SOURCE_INVALID, s->callsign, "Source invalid");
        return;
    }
    if (p->nf < min_fields(p->type)) {
        sess_error(s, FSD_ERR_SYNTAX, "", "Minimum field count requirement not satisfied");
        return;
    }
    handle_packet(s->srv, s, p);
}

static void process_input(session *s)
{
    for (;;) {
        slice line;
        size_t used;
        fsd_packet pkt;
        int r;
        if (s->dead || s->state == SESS_AUTH || s->state == SESS_CLOSING)
            return;
        r = fsd_next_line(buf_slice(&s->in), &line, &used);
        if (r == 0)
            return;
        if (r < 0) {
            sess_fail(s, FSD_ERR_SYNTAX, "Line too long");
            return;
        }
        if (line.n > 0 && line.p[line.n - 1] == '\0') /* xPilot/vPilot tolerate one trailing NUL */
            line.n--;
        if (memchr(line.p, '\r', line.n) != NULL || memchr(line.p, '\0', line.n) != NULL) {
            /* Relayed verbatim, a bare CR would split the line for clients
             * that frame on CR, letting it carry a forged packet. */
            sess_error(s, FSD_ERR_SYNTAX, "", "Invalid character in packet");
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
        buf_consume(&s->in, used);
    }
}

static void on_readable(loop *l, sock_t sock, unsigned ev, void *ud)
{
    session *s = ud;
    (void)l;
    (void)sock;
    if (ev & LOOP_WRITE) {
        mark_dirty(s);
        if (!(ev & LOOP_READ))
            return;
    }
    if (s->state == SESS_CLOSING) {
        char sink[512];
        while (sock_recv(s->sock, sink, sizeof sink) > 0)
            ;
        return;
    }
    for (;;) {
        long r;
        if (buf_reserve(&s->in, 4096) != 0) {
            /* A full input buffer without a complete line. */
            sess_fail(s, FSD_ERR_SYNTAX, "Line too long");
            return;
        }
        r = sock_recv(s->sock, s->in.p + s->in.len, s->in.cap - s->in.len);
        if (r > 0) {
            s->in.len += (size_t)r;
            s->last_rx_ms = loop_now_ms();
            process_input(s);
            if (s->dead)
                return;
            continue;
        }
        if (r == -1)
            return;
        sess_close(s, r == 0 ? "peer closed" : "read error");
        return;
    }
}

/* ---- lifecycle ------------------------------------------------------------- */

fsd_server *fsd_server_start(const fsd_config *cfg, loop *l, workers *w, int *bound_ports)
{
    fsd_server *srv = calloc(1, sizeof *srv);
    size_t i;
    if (srv == NULL)
        return NULL;
    srv->cfg = *cfg;
    srv->l = l;
    srv->w = w;
    srv->reg = registry_new(cfg->pilot_range_nm * METERS_PER_NM);
    buf_init(&srv->scratch, FSD_MAX_LINE * 2u);
    if (srv->reg == NULL) {
        free(srv);
        return NULL;
    }
    for (i = 0; i < cfg->n_listen && i < 8; i++) {
        int port = 0;
        sock_t ls = sock_listen(cfg->listen_addrs[i], 128, &port);
        if (ls == SOCK_INVALID || loop_add(l, ls, LOOP_READ, on_accept, srv) != 0) {
            log_error("fsd: cannot listen on %s", cfg->listen_addrs[i]);
            sock_close(ls);
            fsd_server_stop(srv);
            return NULL;
        }
        srv->listeners[srv->n_listeners++] = ls;
        if (bound_ports)
            bound_ports[i] = port;
        log_info("fsd: listening on %s (port %d)", cfg->listen_addrs[i], port);
    }
    return srv;
}

void fsd_server_tick(fsd_server *srv)
{
    long long now = loop_now_ms();
    session *s, *next;
    for (s = srv->all; s; s = next) {
        next = s->all_next;
        switch (s->state) {
        case SESS_IDENT:
        case SESS_AUTH:
            if (now - s->login_at_ms > srv->cfg.login_timeout_ms)
                sess_close(s, "login timeout");
            break;
        case SESS_ONLINE:
            if (now - s->last_rx_ms > srv->cfg.idle_timeout_ms)
                sess_close(s, "idle timeout");
            break;
        case SESS_CLOSING:
            if (now > s->close_deadline_ms)
                sess_close(s, "close deadline");
            break;
        }
    }
    fsd_server_flush(srv);
}

void fsd_server_stop(fsd_server *srv)
{
    size_t i;
    if (srv == NULL)
        return;
    while (srv->all)
        sess_close(srv->all, "server stopping");
    for (i = 0; i < srv->n_listeners; i++) {
        loop_remove(srv->l, srv->listeners[i]);
        sock_close(srv->listeners[i]);
    }
    srv->dirty = NULL;
    fsd_server_flush(srv);
    /* Sessions still referenced by in-flight jobs are freed by the job's
     * done() through the graveyard; stop the workers before calling this. */
    registry_free(srv->reg);
    buf_free(&srv->scratch);
    free(srv);
}

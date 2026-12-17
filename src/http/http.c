/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "http/http.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "net/sock.h"

#define MAX_HEADERS 64

typedef struct conn conn;

struct http_req {
    conn *c;           /* NULL once the connection is gone */
    buf data;          /* copy of head + body */
    slice method, path, query, body;
    slice hname[MAX_HEADERS], hval[MAX_HEADERS];
    int nh;
    int head_only;
    int streaming;
    int upgraded;      /* streaming, and the client's bytes go to on_data */
    void (*on_data)(void *ud, const char *p, size_t n);
    void (*on_close)(void *ud);
    void *ud;
    void *user;
    char ip[64];
};

struct conn {
    http_server *srv;
    sock_t sock;
    buf in, out;
    http_req *req;     /* in progress */
    int keepalive;
    int close_after;   /* close once output drains */
    int dead;
    int in_process;    /* process() is on the stack: do not re-enter */
    int more;          /* complete requests left over by the dispatch budget */
    size_t scanned;    /* bytes of the next head already searched for its end */
    size_t need;       /* bytes the next request needs (head known), or 0 */
    unsigned events;   /* LOOP_READ/LOOP_WRITE currently registered */
    long long last_ms, head_start_ms;
    long long req_ms;      /* when the current request was dispatched */
    long long write_ms;    /* last write progress, or when output got queued */
    long long pending_ms;  /* when output last went from empty to queued */
    char ip[64];
    char group[64];    /* per-address key: the IP, or an IPv6 /64 */
    conn *next, *prev, *grave_next;
};

struct http_server {
    http_config cfg;
    loop *l;
    sock_t listener;
    conn *all;
    size_t n_conns;
    conn *graveyard;
    unsigned long long accepted;
    unsigned long long status_count[600]; /* responses by status code, 100..599 */
};

static void count_status(http_server *srv, int status)
{
    if (status >= 100 && status < 600)
        srv->status_count[status]++;
}

/* Stop parsing further pipelined requests while this much output is queued. */
#define OUT_BACKPRESSURE (256u * 1024)
/* Requests dispatched per connection per loop pass. One client pipelining
 * small requests must not hold the loop thread (and so FSD) for long. */
#define DISPATCH_BUDGET 16
/* Connections accepted per listener callback. With a level-triggered loop
 * the rest wait for the next pass, so a connect flood cannot keep this
 * callback (and the loop) busy forever. */
#define ACCEPT_BATCH 64
/* Bytes read per connection per loop pass. */
#define READ_BUDGET (256u * 1024)
/* Idle buffers bigger than this are released (a 1 MiB POST must not pin
 * 1 MiB for the life of a keep-alive connection). */
#define IN_KEEP (64u * 1024)
#define OUT_KEEP (256u * 1024)

void http_config_defaults(http_config *c)
{
    memset(c, 0, sizeof *c);
    c->listen_addr = ":8000";
    c->max_head = 16 * 1024;
    c->max_body = 1024 * 1024;
    c->out_limit = 32u * 1024 * 1024;
    c->idle_timeout_ms = 30000;
    c->head_timeout_ms = 10000;
    c->max_conns = 1024;
    c->max_conns_per_ip = 64;
    c->handler_timeout_ms = 60000;
    c->stream_out_limit = 1024u * 1024;
}

static const char *reason(int status)
{
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 302: return "Found";
    case 303: return "See Other";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 411: return "Length Required";
    case 413: return "Payload Too Large";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    default: return "Status";
    }
}

/* ---- connection lifecycle ---- */

static void free_req(http_req *r)
{
    buf_free(&r->data);
    free(r);
}

static void conn_close(conn *c)
{
    http_server *srv = c->srv;
    if (c->dead)
        return;
    c->dead = 1;
    loop_remove(srv->l, c->sock);
    sock_close(c->sock);
    if (c->prev)
        c->prev->next = c->next;
    else
        srv->all = c->next;
    if (c->next)
        c->next->prev = c->prev;
    srv->n_conns--;
    if (c->req) {
        http_req *r = c->req;
        c->req = NULL;
        r->c = NULL;
        if (r->streaming) {
            if (r->on_close)
                r->on_close(r->ud);
            free_req(r);
        }
        /* otherwise a pending handler will respond later and free it */
    }
    c->grave_next = srv->graveyard;
    srv->graveyard = c;
}

static size_t in_cap(const conn *c) { return c->srv->cfg.max_head + c->srv->cfg.max_body; }

/* No further request will be read: input is drained and dropped (so a
 * client cannot park a megabyte behind an event stream, and a FIN is still
 * seen). */
static int discarding(const conn *c)
{
    return c->close_after || (c->req != NULL && c->req->streaming && !c->req->upgraded);
}

static int upgraded(const conn *c) { return c->req != NULL && c->req->upgraded && !c->close_after; }

/* Room for more input. While a request is with its handler, buffer at most
 * one more head; otherwise a full request. A full buffer with no request
 * pending always holds a complete request (anything else got 431 or 413)
 * that waits on backpressure or the dispatch budget, both of which poll for
 * writability, so pausing reads lets TCP flow control hold a client back
 * without ever leaving the connection with nothing to wait for. */
static size_t in_room(const conn *c)
{
    size_t lim = c->req != NULL ? c->srv->cfg.max_head : in_cap(c);
    return c->in.len < lim ? lim - c->in.len : 0;
}

/* Note that output is about to be queued (starts the stall clocks). */
static void out_queue(conn *c)
{
    if (c->out.len == 0)
        c->pending_ms = c->write_ms = loop_now_ms();
}

static void arm(conn *c)
{
    /* Leftover requests (c->more) poll for writability too: the socket is
     * almost always writable, so the next pass resumes them. */
    unsigned want = (c->out.len > 0 || c->more ? LOOP_WRITE : 0u) |
                    (discarding(c) || upgraded(c) || in_room(c) > 0 ? LOOP_READ : 0u);
    if (c->dead)
        return;
    if (want != c->events) {
        loop_set_events(c->srv->l, c->sock, want);
        c->events = want;
    }
}

static void try_write(conn *c)
{
    while (c->out.len > 0) {
        long n = sock_send(c->sock, c->out.p, c->out.len);
        if (n == -1)
            break;
        if (n < 0) {
            conn_close(c);
            return;
        }
        if (n > 0)
            c->write_ms = loop_now_ms();
        buf_consume(&c->out, (size_t)n);
    }
    if (c->out.len == 0 && c->out.cap > OUT_KEEP)
        buf_free(&c->out);
    if (c->out.len == 0 && c->close_after) {
        conn_close(c);
        return;
    }
    arm(c);
}

static void process(conn *c);

/* ---- parsing ---- */

static int ieq(slice a, const char *b)
{
    size_t i, n = strlen(b);
    if (a.n != n)
        return 0;
    for (i = 0; i < n; i++) {
        char x = a.p[i], y = b[i];
        if (x >= 'A' && x <= 'Z')
            x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z')
            y = (char)(y + 32);
        if (x != y)
            return 0;
    }
    return 1;
}

static slice trim(slice s)
{
    while (s.n && (s.p[0] == ' ' || s.p[0] == '\t')) {
        s.p++;
        s.n--;
    }
    while (s.n && (s.p[s.n - 1] == ' ' || s.p[s.n - 1] == '\t'))
        s.n--;
    return s;
}

static void reply_error_close(conn *c, int status)
{
    buf *o = &c->out;
    count_status(c->srv, status);
    out_queue(c);
    buf_puts(o, "HTTP/1.1 ");
    buf_put_i64(o, status);
    buf_putc(o, ' ');
    buf_puts(o, reason(status));
    buf_puts(o, "\r\nContent-Type: text/plain\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    c->close_after = 1;
    try_write(c);
}

static int header_count(const http_req *r, const char *name)
{
    int i, n = 0;
    for (i = 0; i < r->nh; i++)
        if (ieq(r->hname[i], name))
            n++;
    return n;
}

/* Is `tok` in the comma-separated lists of every `name` header? */
static int has_token(const http_req *r, const char *name, const char *tok)
{
    int h;
    for (h = 0; h < r->nh; h++) {
        slice v;
        size_t i = 0;
        if (!ieq(r->hname[h], name))
            continue;
        v = r->hval[h];
        while (i <= v.n) {
            size_t j = i;
            while (j < v.n && v.p[j] != ',')
                j++;
            if (ieq(trim(slice_make(v.p + i, j - i)), tok))
                return 1;
            i = j + 1;
        }
    }
    return 0;
}

/* Find "\r\n\r\n" in p[0..n). Returns the head length including it, or 0.
 * Bytes before `from` were already searched, so a head that arrives a byte
 * at a time costs O(n), not O(n^2). */
static size_t head_len(const char *p, size_t n, size_t from)
{
    size_t i;
    for (i = from > 3 ? from : 3; i < n; i++)
        if (p[i] == '\n' && p[i - 1] == '\r' && p[i - 2] == '\n' && p[i - 3] == '\r')
            return i + 1;
    return 0;
}

/* RFC 9110 token character. */
static int is_tchar(char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
           (ch != '\0' && strchr("!#$%&'*+-.^_`|~", ch) != NULL);
}

static int parse_head(http_req *r, size_t hlen, int *version_minor)
{
    const char *p = r->data.p, *end = p + hlen - 2, *line_end, *sp1, *sp2, *q, *k;
    line_end = memchr(p, '\r', (size_t)(end - p));
    if (line_end == NULL || line_end[1] != '\n')
        return -1;
    sp1 = memchr(p, ' ', (size_t)(line_end - p));
    if (sp1 == NULL || sp1 == p)
        return -1;
    sp2 = memchr(sp1 + 1, ' ', (size_t)(line_end - sp1 - 1));
    if (sp2 == NULL)
        return -1;
    r->method = slice_make(p, (size_t)(sp1 - p));
    for (k = p; k < sp1; k++)
        if (!is_tchar(*k))
            return -1;
    /* "HTTP/1.x": any 1.x minor above 0 is served as 1.1 (RFC 9110 2.5). */
    if ((size_t)(line_end - sp2 - 1) != 8 || memcmp(sp2 + 1, "HTTP/1.", 7) != 0 || sp2[8] < '0' || sp2[8] > '9')
        return -1;
    *version_minor = sp2[8] == '0' ? 0 : 1;
    r->path = slice_make(sp1 + 1, (size_t)(sp2 - sp1 - 1));
    if (r->path.n == 0 || r->path.p[0] != '/')
        return -1;
    /* The target is visible ASCII: no NUL, CR, bare LF, other controls,
     * DEL or 8-bit bytes (clients percent-encode those), so nothing odd
     * reaches routing, file lookup or the logs. */
    for (k = r->path.p; k < r->path.p + r->path.n; k++)
        if (*k < 0x21 || *k > 0x7e)
            return -1;
    q = memchr(r->path.p, '?', r->path.n);
    if (q) {
        r->query = slice_make(q + 1, (size_t)(r->path.p + r->path.n - q - 1));
        r->path.n = (size_t)(q - r->path.p);
    }
    p = line_end + 2;
    while (p < end) {
        const char *colon;
        line_end = memchr(p, '\r', (size_t)(end - p) + 1);
        if (line_end == NULL || line_end[1] != '\n')
            return -1;
        colon = memchr(p, ':', (size_t)(line_end - p));
        if (colon == NULL || colon == p || r->nh >= MAX_HEADERS)
            return -1;
        /* Strict: header names are tokens (no whitespace before ':'), values
         * have no control characters other than tab (no bare LF). */
        {
            for (k = p; k < colon; k++)
                if (!is_tchar(*k))
                    return -1;
            for (k = colon + 1; k < line_end; k++)
                if (((unsigned char)*k < 0x20 && *k != '\t') || *k == 0x7f)
                    return -1;
        }
        r->hname[r->nh] = slice_make(p, (size_t)(colon - p));
        r->hval[r->nh] = trim(slice_make(colon + 1, (size_t)(line_end - colon - 1)));
        r->nh++;
        p = line_end + 2;
    }
    return 0;
}

/* Parse and dispatch buffered requests from c->in starting at *off. */
static void dispatch(conn *c, size_t *off)
{
    http_server *srv = c->srv;
    int budget = DISPATCH_BUDGET;
    while (!c->dead && c->req == NULL && !c->close_after && *off < c->in.len && c->out.len < OUT_BACKPRESSURE) {
        const char *in = c->in.p + *off;
        size_t avail = c->in.len - *off, hlen;
        http_req *r;
        int minor = 1;
        uint64_t clen = 0;
        slice v;

        if (budget == 0) {
            c->more = 1; /* resume on the next pass */
            return;
        }
        if (c->head_start_ms == 0)
            c->head_start_ms = loop_now_ms(); /* leftover bytes of a pipelined request */
        if (c->need && avail < c->need)
            return; /* the body is still arriving */
        hlen = head_len(in, avail, c->scanned);
        if (hlen == 0) {
            c->scanned = avail;
            if (avail > srv->cfg.max_head)
                reply_error_close(c, 431);
            return;
        }
        if (hlen > srv->cfg.max_head) {
            reply_error_close(c, 431);
            return;
        }
        r = calloc(1, sizeof *r);
        if (r == NULL) {
            conn_close(c);
            return;
        }
        buf_init(&r->data, hlen + srv->cfg.max_body);
        buf_put(&r->data, in, hlen);
        if (r->data.err || parse_head(r, hlen, &minor) != 0) {
            free_req(r);
            reply_error_close(c, 400);
            return;
        }
        if (http_header(r, "Transfer-Encoding").n) {
            free_req(r);
            reply_error_close(c, 411);
            return;
        }
        v = http_header(r, "Content-Length");
        if (header_count(r, "Content-Length") > 1 ||
            (header_count(r, "Content-Length") == 1 && slice_to_u64(v, 10, &clen) != 0) ||
            header_count(r, "Host") > 1) {
            free_req(r);
            reply_error_close(c, 400);
            return;
        }
        if (clen > srv->cfg.max_body) {
            free_req(r);
            reply_error_close(c, 413);
            return;
        }
        if (avail < hlen + clen) {
            free_req(r); /* wait for the rest of the body without reparsing */
            c->need = hlen + (size_t)clen;
            return;
        }
        {
            /* Re-anchor slices after copying the body (buffer may move). */
            size_t mo = (size_t)(r->method.p - r->data.p), po = (size_t)(r->path.p - r->data.p);
            size_t qo = r->query.p ? (size_t)(r->query.p - r->data.p) : 0;
            size_t ho[MAX_HEADERS], vo[MAX_HEADERS];
            int i;
            for (i = 0; i < r->nh; i++) {
                ho[i] = (size_t)(r->hname[i].p - r->data.p);
                vo[i] = (size_t)(r->hval[i].p - r->data.p);
            }
            buf_put(&r->data, in + hlen, (size_t)clen);
            if (r->data.err) {
                free_req(r);
                reply_error_close(c, 413);
                return;
            }
            r->method.p = r->data.p + mo;
            r->path.p = r->data.p + po;
            r->query.p = r->query.p ? r->data.p + qo : NULL;
            for (i = 0; i < r->nh; i++) {
                r->hname[i].p = r->data.p + ho[i];
                r->hval[i].p = r->data.p + vo[i];
            }
            r->body = slice_make(r->data.p + hlen, (size_t)clen);
        }
        /* Consumed once per pass by process_inner: a memmove per request made
         * a buffer of tiny pipelined requests cost O(n^2). */
        *off += hlen + (size_t)clen;
        c->scanned = 0;
        c->need = 0;
        budget--;

        c->keepalive = minor == 1 ? !has_token(r, "Connection", "close")
                                  : has_token(r, "Connection", "keep-alive") && !has_token(r, "Connection", "close");
        r->head_only = slice_eq_cstr(r->method, "HEAD");
        memcpy(r->ip, c->ip, sizeof r->ip);
        r->c = c;
        c->req = r;
        c->head_start_ms = 0;
        c->req_ms = loop_now_ms();
        srv->cfg.handler(srv->cfg.ctx, r);
        /* The handler may have answered synchronously (c->req cleared). */
    }
}

static void process_inner(conn *c)
{
    size_t off = 0;
    c->more = 0;
    dispatch(c, &off);
    /* Bytes that followed an upgrade request belong to the new protocol. */
    if (!c->dead && upgraded(c) && off < c->in.len) {
        http_req *r = c->req;
        size_t from = off;
        off = c->in.len;
        r->on_data(r->ud, c->in.p + from, c->in.len - from);
    }
    /* Handlers never touch c->in, and the connection's memory lives until
     * http_flush, so this is safe even if c died meanwhile. */
    buf_consume(&c->in, off);
    if (c->in.len == 0 && c->in.cap > IN_KEEP)
        buf_free(&c->in);
}

/* Dispatch buffered requests. Never re-entered: a handler that answers
 * synchronously returns here and the loop above takes the next request, so
 * pipelining cannot grow the stack. */
static void process(conn *c)
{
    if (c->in_process)
        return;
    c->in_process = 1;
    process_inner(c);
    c->in_process = 0; /* c may be dead, but stays allocated until http_flush */
    arm(c);            /* c->more may need a wakeup */
}

/* ---- loop callbacks ---- */

static void on_conn(loop *l, sock_t s, unsigned ev, void *ud)
{
    conn *c = ud;
    (void)l;
    (void)s;
    if (ev & LOOP_WRITE) {
        try_write(c);
        if (c->dead)
            return;
        if (c->req == NULL && c->in.len > 0)
            process(c); /* backpressure released */
        if (c->dead)
            return;
    }
    if ((ev & LOOP_ERROR) && !(c->events & LOOP_READ)) {
        conn_close(c); /* hangup while reads are paused */
        return;
    }
    if (ev & (LOOP_READ | LOOP_ERROR)) {
        char tmp[16384];
        size_t total = 0;
        while (total < READ_BUDGET) {
            int discard = discarding(c), up = upgraded(c);
            size_t room = discard || up ? sizeof tmp : in_room(c);
            long n;
            if (room == 0)
                break; /* paused until process() drains the buffer */
            n = sock_recv(c->sock, tmp, room < sizeof tmp ? room : sizeof tmp);
            if (n == -1)
                break;
            if (n <= 0) {
                conn_close(c);
                return;
            }
            total += (size_t)n;
            c->last_ms = loop_now_ms();
            if (discard)
                continue;
            if (up) {
                c->req->on_data(c->req->ud, tmp, (size_t)n);
                if (c->dead)
                    return;
                continue;
            }
            if (c->head_start_ms == 0 && c->req == NULL)
                c->head_start_ms = c->last_ms;
            buf_put(&c->in, tmp, (size_t)n);
            if (c->in.err) {
                conn_close(c);
                return;
            }
        }
        process(c);
    }
    if (!c->dead)
        arm(c);
}

/* O(connections), at most max_conns string compares per accept. */
static size_t per_ip(const http_server *srv, const char *group)
{
    const conn *c;
    size_t n = 0;
    for (c = srv->all; c; c = c->next)
        if (strcmp(c->group, group) == 0)
            n++;
    return n;
}

static void on_accept(loop *l, sock_t ls, unsigned ev, void *ud)
{
    http_server *srv = ud;
    int i;
    (void)ev;
    for (i = 0; i < ACCEPT_BATCH; i++) {
        char ip[64], group[64];
        sock_t s = sock_accept(ls, ip, sizeof ip);
        conn *c;
        if (s == SOCK_INVALID)
            return;
        srv->accepted++;
        sock_ip_group(ip, group, sizeof group);
        /* A trusted reverse proxy carries everyone's connections: only the
         * global cap applies to it. */
        if (srv->n_conns >= srv->cfg.max_conns ||
            (!(srv->cfg.trusted_proxy && strcmp(ip, srv->cfg.trusted_proxy) == 0) &&
             per_ip(srv, group) >= srv->cfg.max_conns_per_ip)) {
            sock_close(s); /* over the cap: refuse without reading */
            continue;
        }
        c = calloc(1, sizeof *c);
        if (c == NULL) {
            sock_close(s);
            continue;
        }
        c->srv = srv;
        c->sock = s;
        memcpy(c->ip, ip, sizeof c->ip);
        memcpy(c->group, group, sizeof c->group);
        buf_init(&c->in, srv->cfg.max_head + srv->cfg.max_body);
        buf_init(&c->out, srv->cfg.out_limit);
        c->last_ms = loop_now_ms();
        c->events = LOOP_READ;
        if (loop_add(l, s, LOOP_READ, on_conn, c) != 0) {
            sock_close(s);
            buf_free(&c->in);
            buf_free(&c->out);
            free(c);
            continue;
        }
        c->next = srv->all;
        if (srv->all)
            srv->all->prev = c;
        srv->all = c;
        srv->n_conns++;
    }
}

http_server *http_start(const http_config *cfg, loop *l, int *bound_port)
{
    http_server *srv = calloc(1, sizeof *srv);
    if (srv == NULL)
        return NULL;
    srv->cfg = *cfg;
    srv->l = l;
    {
        /* HTTP alone must not use up the descriptors FSD and SQLite need. */
        size_t fds = sock_fd_limit();
        if (fds > 0 && srv->cfg.max_conns > fds / 2) {
            log_warn("http: max_conns %lu is over half the descriptor limit %lu; using %lu",
                     (unsigned long)srv->cfg.max_conns, (unsigned long)fds, (unsigned long)(fds / 2));
            srv->cfg.max_conns = fds / 2;
        }
    }
    srv->listener = sock_listen(cfg->listen_addr, 128, bound_port);
    if (srv->listener == SOCK_INVALID || loop_add(l, srv->listener, LOOP_READ, on_accept, srv) != 0) {
        log_error("http: cannot listen on %s", cfg->listen_addr);
        if (srv->listener != SOCK_INVALID)
            sock_close(srv->listener);
        free(srv);
        return NULL;
    }
    log_info("http: listening on %s", cfg->listen_addr);
    return srv;
}

void http_flush(http_server *srv)
{
    while (srv->graveyard) {
        conn *c = srv->graveyard;
        srv->graveyard = c->grave_next;
        buf_free(&c->in);
        buf_free(&c->out);
        free(c);
    }
}

void http_tick(http_server *srv)
{
    long long now = loop_now_ms();
    conn *c, *next;
    for (c = srv->all; c; c = next) {
        next = c->next;
        if (c->dead)
            continue; /* closed by an on_close callback in this sweep */
        /* Slow readers: no write progress for a whole idle period, or (for a
         * stream, whose output never ends) output that has not drained for
         * that long. Applies even while a handler or stream owns the
         * connection. */
        if (c->out.len > 0 && (now - c->write_ms > srv->cfg.idle_timeout_ms ||
                               (c->req && c->req->streaming && now - c->pending_ms > srv->cfg.idle_timeout_ms))) {
            log_info("http: %s is not reading its output; closing", c->ip);
            conn_close(c);
            continue;
        }
        if (c->req != NULL) {
            /* A handler that never answers must not hold the connection (and
             * its per-address slot) forever. A late answer just frees r. */
            if (!c->req->streaming && srv->cfg.handler_timeout_ms > 0 &&
                now - c->req_ms > srv->cfg.handler_timeout_ms) {
                log_warn("http: %s request unanswered after %d ms; closing", c->ip, srv->cfg.handler_timeout_ms);
                conn_close(c);
            }
            continue;
        }
        if (c->head_start_ms && now - c->head_start_ms > srv->cfg.head_timeout_ms)
            conn_close(c);
        else if (now - c->last_ms > srv->cfg.idle_timeout_ms)
            conn_close(c);
    }
    http_flush(srv);
}

void http_stop(http_server *srv)
{
    if (srv == NULL)
        return;
    while (srv->all)
        conn_close(srv->all);
    http_flush(srv);
    loop_remove(srv->l, srv->listener);
    sock_close(srv->listener);
    free(srv);
}

void http_get_stats(const http_server *srv, http_stats *out)
{
    out->connections = srv->n_conns;
    out->accepted = srv->accepted;
}

unsigned long long http_status_count(const http_server *srv, int status)
{
    return status >= 100 && status < 600 ? srv->status_count[status] : 0;
}

/* ---- request accessors ---- */

slice http_method(const http_req *r) { return r->method; }
slice http_path(const http_req *r) { return r->path; }
slice http_query(const http_req *r) { return r->query; }
slice http_body(const http_req *r) { return r->body; }
const char *http_peer_ip(const http_req *r) { return r->ip; }
int http_is_head(const http_req *r) { return r->head_only; }
void http_set_user(http_req *r, void *user) { r->user = user; }
void *http_user(const http_req *r) { return r->user; }

slice http_header_last(const http_req *r, const char *name)
{
    int i;
    for (i = r->nh - 1; i >= 0; i--)
        if (ieq(r->hname[i], name))
            return r->hval[i];
    return slice_make("", 0);
}

slice http_header(const http_req *r, const char *name)
{
    int i;
    for (i = 0; i < r->nh; i++)
        if (ieq(r->hname[i], name))
            return r->hval[i];
    return slice_make("", 0);
}

/* ---- responses ---- */

/* A header value: no CR, LF or other controls except tab. */
static int value_ok(const char *v)
{
    for (; *v; v++)
        if (((unsigned char)*v < 0x20 && *v != '\t') || *v == 0x7f)
            return 0;
    return 1;
}

/* extra_headers: whole "Name: value\r\n" lines with token names. A value
 * that carried CR or LF (say, from user input) would otherwise split the
 * response or inject headers. */
static int headers_ok(const char *h)
{
    while (*h) {
        const char *p = h;
        while (is_tchar(*p))
            p++;
        if (p == h || *p != ':')
            return 0;
        for (p++; *p != '\r'; p++)
            if (*p == '\0' || *p == '\n' || ((unsigned char)*p < 0x20 && *p != '\t') || *p == 0x7f)
                return 0;
        if (p[1] != '\n')
            return 0;
        h = p + 2;
    }
    return 1;
}

static void put_status(buf *o, int status)
{
    buf_puts(o, "HTTP/1.1 ");
    buf_put_i64(o, status);
    buf_putc(o, ' ');
    buf_puts(o, reason(status));
    buf_puts(o, "\r\n");
}

void http_respond(http_req *r, int status, const char *content_type, const char *extra_headers, const void *body,
                  size_t n)
{
    conn *c = r->c;
    if (c == NULL || c->dead) {
        free_req(r);
        return;
    }
    if ((content_type && !value_ok(content_type)) || (extra_headers && !headers_ok(extra_headers))) {
        log_error("http: handler built a malformed response header for %.*s; sending 500", (int)r->path.n,
                  r->path.p);
        status = 500;
        content_type = "text/plain";
        extra_headers = NULL;
        body = "bad response header\n";
        n = 20;
    }
    count_status(c->srv, status);
    out_queue(c);
    put_status(&c->out, status);
    if (content_type) {
        buf_puts(&c->out, "Content-Type: ");
        buf_puts(&c->out, content_type);
        buf_puts(&c->out, "\r\n");
    }
    buf_puts(&c->out, "Content-Length: ");
    buf_put_u64(&c->out, n);
    buf_puts(&c->out, "\r\n");
    if (extra_headers)
        buf_puts(&c->out, extra_headers);
    buf_puts(&c->out, c->keepalive ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n");
    if (!r->head_only && n)
        buf_put(&c->out, body, n);
    c->req = NULL;
    free_req(r);
    if (c->out.err) {
        conn_close(c);
        return;
    }
    if (!c->keepalive)
        c->close_after = 1;
    c->last_ms = loop_now_ms();
    try_write(c);
    if (!c->dead)
        process(c); /* a pipelined request may already be buffered */
}

void http_respond_buf(http_req *r, int status, const char *content_type, const char *extra_headers, const buf *b)
{
    if (b->err) {
        http_respond(r, 500, "text/plain", NULL, "response too large\n", 19);
        return;
    }
    http_respond(r, status, content_type, extra_headers, b->p, b->len);
}

int http_stream_begin(http_req *r, const char *content_type, const char *extra_headers,
                      void (*on_close)(void *ud), void *ud)
{
    conn *c = r->c;
    if (c == NULL || c->dead)
        return -1;
    if (content_type == NULL || !value_ok(content_type) || (extra_headers && !headers_ok(extra_headers))) {
        log_error("http: malformed stream header for %.*s", (int)r->path.n, r->path.p);
        return -1; /* the caller still owns r and answers it */
    }
    r->streaming = 1;
    r->on_close = on_close;
    r->ud = ud;
    c->keepalive = 0;
    count_status(c->srv, 200);
    out_queue(c);
    put_status(&c->out, 200);
    buf_puts(&c->out, "Content-Type: ");
    buf_puts(&c->out, content_type);
    buf_puts(&c->out, "\r\nCache-Control: no-cache\r\nConnection: close\r\n");
    if (extra_headers)
        buf_puts(&c->out, extra_headers);
    buf_puts(&c->out, "\r\n");
    /* Do not write here: a failed send would close the connection and run
     * on_close before the caller has finished setting up. */
    arm(c);
    return 0;
}

int http_upgrade_begin(http_req *r, const char *extra_headers, void (*on_data)(void *ud, const char *p, size_t n),
                       void (*on_close)(void *ud), void *ud)
{
    conn *c = r->c;
    if (c == NULL || c->dead || on_data == NULL)
        return -1;
    if (extra_headers && !headers_ok(extra_headers)) {
        log_error("http: malformed upgrade header for %.*s", (int)r->path.n, r->path.p);
        return -1;
    }
    r->streaming = 1;
    r->upgraded = 1;
    r->on_data = on_data;
    r->on_close = on_close;
    r->ud = ud;
    c->keepalive = 0;
    count_status(c->srv, 101);
    out_queue(c);
    buf_puts(&c->out, "HTTP/1.1 101 Switching Protocols\r\n");
    if (extra_headers)
        buf_puts(&c->out, extra_headers);
    buf_puts(&c->out, "\r\n");
    arm(c);
    return 0;
}

int http_stream_write(http_req *r, const void *p, size_t n)
{
    conn *c = r->c;
    if (c == NULL || c->dead)
        return -1;
    /* A subscriber that is behind (output still queued) may lag by at most
     * stream_out_limit. One write while caught up may be bigger (a full
     * snapshot), bounded by out_limit. */
    if (c->out.len > 0 && c->out.len + n > c->srv->cfg.stream_out_limit) {
        log_warn("http: %s stream fell %lu bytes behind; closing", c->ip, (unsigned long)c->out.len);
        conn_close(c); /* runs on_close and frees r */
        return -1;
    }
    out_queue(c);
    buf_put(&c->out, p, n);
    if (c->out.err) {
        log_warn("http: %s stream overflow; closing", c->ip);
        conn_close(c); /* runs on_close and frees r */
        return -1;
    }
    try_write(c);
    return c->dead ? -1 : 0;
}

void http_stream_end(http_req *r)
{
    conn *c = r->c;
    if (c && !c->dead) {
        c->req = NULL;
        c->close_after = 1;
        r->c = NULL;
        try_write(c);
    }
    free_req(r);
}

/* ---- helpers ---- */

static int hexv(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

/* Percent-decode v into out. On any failure out is "" (never a truncated or
 * unterminated value a caller could mistake for the real one). */
static int decode_into(slice v, char *out, size_t cap)
{
    size_t i, o = 0;
    if (cap == 0)
        return -1;
    out[0] = '\0';
    for (i = 0; i < v.n; i++) {
        char ch = v.p[i];
        if (ch == '+') {
            ch = ' ';
        } else if (ch == '%') {
            int hi, lo;
            if (i + 2 >= v.n) {
                out[0] = '\0';
                return -1;
            }
            hi = hexv(v.p[i + 1]);
            lo = hexv(v.p[i + 2]);
            if (hi < 0 || lo < 0) {
                out[0] = '\0';
                return -1;
            }
            ch = (char)(hi * 16 + lo);
            i += 2;
        }
        if (ch == '\0' || o + 1 >= cap) {
            out[0] = '\0';
            return -1;
        }
        out[o++] = ch;
    }
    out[o] = '\0';
    return 0;
}

int http_form_get(slice form, const char *key, char *out, size_t cap)
{
    size_t klen = strlen(key), i = 0;
    if (cap > 0)
        out[0] = '\0';
    if (form.p == NULL)
        return -1;
    while (i <= form.n) {
        size_t j = i;
        slice pair;
        while (j < form.n && form.p[j] != '&')
            j++;
        pair = slice_make(form.p + i, j - i);
        if (pair.n >= klen && memcmp(pair.p, key, klen) == 0 && (pair.n == klen || pair.p[klen] == '=')) {
            slice v = pair.n == klen ? slice_make("", 0) : slice_make(pair.p + klen + 1, pair.n - klen - 1);
            return decode_into(v, out, cap);
        }
        i = j + 1;
    }
    return -1;
}

int http_cookie_get(const http_req *r, const char *name, char *out, size_t cap)
{
    int h;
    size_t nlen = strlen(name);
    if (cap > 0)
        out[0] = '\0'; /* also the result when absent or too long */
    for (h = 0; h < r->nh; h++) {
        slice v;
        size_t i = 0;
        if (!ieq(r->hname[h], "Cookie"))
            continue;
        v = r->hval[h];
        while (i < v.n) {
            size_t j = i, k;
            slice pair;
            while (j < v.n && v.p[j] != ';')
                j++;
            pair = trim(slice_make(v.p + i, j - i));
            if (pair.n > nlen && memcmp(pair.p, name, nlen) == 0 && pair.p[nlen] == '=') {
                k = pair.n - nlen - 1;
                if (k + 1 > cap)
                    return -1;
                memcpy(out, pair.p + nlen + 1, k);
                out[k] = '\0';
                return 0;
            }
            i = j + 1;
        }
    }
    return -1;
}

void html_put_n(buf *b, const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        switch (s[i]) {
        case '&': buf_puts(b, "&amp;"); break;
        case '<': buf_puts(b, "&lt;"); break;
        case '>': buf_puts(b, "&gt;"); break;
        case '"': buf_puts(b, "&quot;"); break;
        case '\'': buf_puts(b, "&#39;"); break;
        default: buf_putc(b, s[i]);
        }
    }
}

void html_put(buf *b, const char *s) { html_put_n(b, s ? s : "", s ? strlen(s) : 0); }

void url_put(buf *b, const char *s)
{
    static const char hex[] = "0123456789ABCDEF";
    for (; s && *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' ||
            ch == '_' || ch == '.' || ch == '~') {
            buf_putc(b, (char)ch);
        } else {
            buf_putc(b, '%');
            buf_putc(b, hex[ch >> 4]);
            buf_putc(b, hex[ch & 15]);
        }
    }
}

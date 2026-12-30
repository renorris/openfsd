/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "http/http.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "net/ipcount.h"
#include "net/sock.h"
#include "text/server.h"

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
    void (*on_close)(void *ud);
    void *ud;
    void *user;
    text_lang lang;
    char ip[64];
};

struct http_shared {
    int refs;
    int unread; /* of them, the answers that are under way: out_total has it once */
    buf b;
};

struct conn {
    http_server *srv;
    sock_t sock;
    buf in, out;
    http_shared *big;  /* sent after out, from big_off; tail comes after it */
    size_t big_off;
    buf tail;
    http_req *req;     /* in progress */
    int keepalive;
    int close_after;   /* close once output drains */
    int dead;
    int in_process;    /* process() is on the stack: do not re-enter */
    int more;          /* complete requests left over by the dispatch budget */
    size_t scanned;    /* bytes of the next head already searched for its end */
    size_t need;       /* bytes the next request needs (head known), or 0; set_need */
    size_t out_counted; /* its part of out_total, without big */
    size_t sent;       /* since output last went from empty to queued */
    int known;         /* http_set_known */
    long long hold_ms; /* nothing is read or dispatched before this, or 0 */
    unsigned events;   /* LOOP_READ/LOOP_WRITE currently registered */
    long long last_ms, head_start_ms;
    long long req_ms;      /* when the current request was dispatched */
    long long write_ms;    /* last write progress, or when output got queued */
    long long pending_ms;  /* when output last went from empty to queued */
    char ip[64];
    ipcount_who *who;  /* whose it is */
    conn *next, *prev, *grave_next;
};

struct http_server {
    http_config cfg;
    loop *l;
    sock_t listener;
    conn *all;
    size_t n_conns;
    ipcount who;                  /* how many of them each address has */
    conn *graveyard;
    size_t need_total, out_total; /* of all connections: need, and output queued */
    int pass_left;                /* requests above one for each connection in this pass */
    unsigned long long accepted, refused, dropped[HTTP_DROPS];
    log_limit slow_log, no_answer_log, header_log, behind_log;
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
/* And of all connections together, above the first of each. */
#define PASS_BUDGET 256
/* Connections accepted per listener callback. With a level-triggered loop
 * the rest wait for the next pass, so a connect flood cannot keep this
 * callback (and the loop) busy forever. */
#define ACCEPT_BATCH 64
#define LISTEN_BACKLOG 1024
/* Bytes read per connection per loop pass. */
#define READ_BUDGET (256u * 1024)
/* Idle buffers bigger than this are released (a 1 MiB POST must not pin
 * 1 MiB for the life of a keep-alive connection). */
#define IN_KEEP (16u * 1024)
#define OUT_KEEP (16u * 1024)
/* Bytes a second. A request gets a second above head_timeout_ms for so many,
 * an answer above idle_timeout_ms: whoever does not reach that is cut off. A
 * modem was faster. */
#define MIN_IN_RATE 8192
#define MIN_OUT_RATE 1024
/* Bytes in one call. Windows takes whatever one call brings, however much is
 * unread already: in pieces it says when it is full, as others do. */
#define SEND_MOST (128u * 1024)
/* A shared body smaller than this is copied. */
#define SHARE_MIN 4096u

void http_config_defaults(http_config *c)
{
    memset(c, 0, sizeof *c);
    c->listen_addr = ":8000";
    c->max_head = 16 * 1024;
    c->max_body = 1024 * 1024;
    c->out_limit = 32u * 1024 * 1024;
    c->idle_timeout_ms = 30000;
    c->head_timeout_ms = 10000;
    c->max_body_total = 8u * 1024 * 1024;
    c->max_out_total = 64u * 1024 * 1024;
    c->max_conns = 4096;
    c->max_conns_per_ip = 1024;
    c->max_conns_per_48 = 1024;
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

/* What is still to be sent. */
static size_t queued(const conn *c)
{
    return c->out.len + c->tail.len + (c->big != NULL ? c->big->b.len - c->big_off : 0);
}

/* Where more output goes. */
static buf *out_buf(conn *c) { return c->big != NULL ? &c->tail : &c->out; }

static void count_out(conn *c)
{
    size_t now = c->dead ? 0 : c->out.len + c->tail.len;
    c->srv->out_total += now - c->out_counted;
    c->out_counted = now;
}

static void set_need(conn *c, size_t need)
{
    c->srv->need_total += need - c->need;
    c->need = need;
}

/* A shared body is in memory once, so it counts once: from the first answer
 * with it until the last one is read. */
static void big_set(conn *c, http_shared *s)
{
    s->refs++;
    if (s->unread++ == 0)
        c->srv->out_total += s->b.len;
    c->big = s;
    c->big_off = 0;
}

static void big_drop(conn *c)
{
    if (c->big == NULL)
        return;
    if (--c->big->unread == 0)
        c->srv->out_total -= c->big->b.len;
    http_shared_free(c->big);
    c->big = NULL;
}

static void big_done(conn *c)
{
    buf was = c->out;
    big_drop(c);
    c->out = c->tail;
    c->tail = was; /* empty */
}

static void conn_close(conn *c)
{
    http_server *srv = c->srv;
    if (c->dead)
        return;
    c->dead = 1;
    count_out(c);
    set_need(c, 0);
    big_drop(c);
    loop_remove(srv->l, c->sock);
    sock_close(c->sock);
    if (c->prev)
        c->prev->next = c->next;
    else
        srv->all = c->next;
    if (c->next)
        c->next->prev = c->prev;
    srv->n_conns--;
    ipcount_leave(&srv->who, c->who);
    c->who = NULL;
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

/* No further request will be read: input is drained and dropped (so a
 * client cannot park a megabyte behind an event stream, and a FIN is still
 * seen). */
static int discarding(const conn *c) { return c->close_after || (c->req != NULL && c->req->streaming); }

/* Room for more input: one head (and a byte, which tells that it is too long),
 * or, once a head has said how long its body is, that request and no more. A
 * full buffer with no request pending always holds a complete request
 * (anything else got 431 or 413) that waits on backpressure or the dispatch
 * budget, both of which poll for writability, or on http_hold, so pausing
 * reads lets TCP flow control hold a client back without ever leaving the
 * connection with nothing to wait for. */
static size_t in_room(const conn *c)
{
    size_t lim = c->need ? c->need : c->srv->cfg.max_head + 1u;
    return c->in.len < lim ? lim - c->in.len : 0;
}

/* Note that output is about to be queued (starts the stall clocks). */
static void out_queue(conn *c)
{
    if (queued(c) == 0) {
        c->pending_ms = c->write_ms = loop_now_ms();
        c->sent = 0;
    }
}

static void arm(conn *c)
{
    /* Leftover requests (c->more) poll for writability too: the socket is
     * almost always writable, so the next pass resumes them. */
    unsigned want = queued(c) > 0 ? LOOP_WRITE : 0u;
    if (c->dead)
        return;
    count_out(c);
    if (c->hold_ms == 0)
        want |= (c->more ? LOOP_WRITE : 0u) | (discarding(c) || in_room(c) > 0 ? LOOP_READ : 0u);
    if (want != c->events) {
        loop_set_events(c->srv->l, c->sock, want);
        c->events = want;
    }
}

/* The answer is sent, and nothing more is read. What the client has sent
 * already is taken off the socket first: a close with something unread is a
 * reset, on which the client's system may throw the answer away. */
static void close_answered(conn *c)
{
    char tmp[16384];
    int i;
    for (i = 0; i < 16 && sock_recv(c->sock, tmp, sizeof tmp) > 0; i++) {
    }
    conn_close(c);
}

static void try_write(conn *c)
{
    while (queued(c) > 0) {
        int big = c->out.len == 0; /* then there is one: tail is only used behind it */
        const char *p = big ? c->big->b.p + c->big_off : c->out.p;
        size_t len = big ? c->big->b.len - c->big_off : c->out.len;
        long n = sock_send(c->sock, p, len < SEND_MOST ? len : SEND_MOST);
        if (n == -1)
            break;
        if (n < 0) {
            conn_close(c);
            return;
        }
        if (n > 0)
            c->write_ms = loop_now_ms();
        c->sent += (size_t)n;
        if (big)
            c->big_off += (size_t)n;
        else
            buf_consume(&c->out, (size_t)n);
        if (c->big != NULL && c->out.len == 0 && c->big_off == c->big->b.len)
            big_done(c);
    }
    if (c->out.len == 0 && c->out.cap > OUT_KEEP)
        buf_free(&c->out);
    if (queued(c) == 0 && c->close_after) {
        close_answered(c);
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
    buf *o = out_buf(c);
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

/* The body that this head announces may come: room for it is found by refusing
 * the largest of those that are under way, and among those the oldest. 0, or
 * -1 if that is this one. */
static int body_room(conn *c, size_t need)
{
    http_server *srv = c->srv;
    set_need(c, need);
    while (srv->need_total > srv->cfg.max_body_total) {
        conn *o, *most = c;
        for (o = srv->all; o; o = o->next)
            if (!o->dead && (o->need > most->need ||
                             (o->need == most->need && o->need > 0 && o->head_start_ms < most->head_start_ms)))
                most = o;
        srv->dropped[HTTP_DROP_MEMORY]++;
        set_need(most, 0);
        if (most == c)
            return -1;
        buf_free(&most->in);
        reply_error_close(most, 503);
    }
    return 0;
}

/* Parse and dispatch buffered requests from c->in starting at *off. */
static void dispatch(conn *c, size_t *off)
{
    http_server *srv = c->srv;
    int budget = DISPATCH_BUDGET;
    while (!c->dead && c->req == NULL && !c->close_after && *off < c->in.len && c->out.len < OUT_BACKPRESSURE &&
           c->big == NULL && c->hold_ms == 0) {
        const char *in = c->in.p + *off;
        size_t avail = c->in.len - *off, hlen;
        http_req *r;
        int minor = 1;
        uint64_t clen = 0;
        slice v;

        if (budget == 0 || (budget < DISPATCH_BUDGET && srv->pass_left <= 0)) {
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
        if (clen > srv->cfg.max_body ||
            (clen > 0 && srv->cfg.body_max != NULL && clen > srv->cfg.body_max(srv->cfg.ctx, r))) {
            free_req(r);
            reply_error_close(c, 413);
            return;
        }
        if (avail < hlen + clen) {
            free_req(r); /* wait for the rest of the body without reparsing */
            if (body_room(c, hlen + (size_t)clen) != 0)
                reply_error_close(c, 503);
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
        set_need(c, 0);
        if (budget-- < DISPATCH_BUDGET)
            srv->pass_left--;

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

static void conn_ready(conn *c, unsigned ev)
{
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
            int discard = discarding(c);
            size_t room = discard ? sizeof tmp : in_room(c);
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

/* Who goes first when a place is needed; -1: nobody takes it away, because
 * somebody waits for an answer that is being made, or watches a stream. */
static int standing(const conn *c)
{
    if (c->dead || c->req != NULL)
        return -1;
    return c->hold_ms != 0 ? 0 : c->known ? 2 : 1;
}

/* Since when nothing has come of it. */
static long long idle_since(const conn *c)
{
    return queued(c) > 0 ? c->pending_ms : c->head_start_ms != 0 ? c->head_start_ms : c->last_ms;
}

enum { OF_ALL, OF_NET, OF_SITE };

/* The connection of `of` (those of who's address, or of its /48) that is idle
 * for longest, or NULL. */
static conn *idlest(const http_server *srv, int of, const ipcount_who *who)
{
    conn *c, *best = NULL;
    for (c = srv->all; c; c = c->next) {
        int st = standing(c);
        if (st < 0 || (of == OF_NET && c->who != who) || (of == OF_SITE && c->who->site != who->site))
            continue;
        if (best == NULL || st < standing(best) || (st == standing(best) && idle_since(c) < idle_since(best)))
            best = c;
    }
    return best;
}

/* Is there a place for a new one from ip, or can one be made? It is counted in
 * who already. O(connections) when one has to be made. */
static int room_for(http_server *srv, const char *ip, const ipcount_who *who)
{
    conn *out;
    int of = OF_ALL;
    /* A trusted reverse proxy carries everyone's connections: only the
     * global cap applies to it. */
    if (srv->cfg.trusted_proxy == NULL || !sock_ip_same(ip, srv->cfg.trusted_proxy)) {
        if (who->n > srv->cfg.max_conns_per_ip)
            of = OF_NET;
        else if (who->site != who && who->site->n > srv->cfg.max_conns_per_48)
            of = OF_SITE;
    }
    if (of == OF_ALL && srv->n_conns < srv->cfg.max_conns)
        return 1;
    out = idlest(srv, of, who);
    if (out == NULL)
        return 0;
    srv->dropped[HTTP_DROP_ROOM]++;
    conn_close(out);
    return 1;
}

static void on_conn(loop *l, sock_t s, unsigned ev, void *ud)
{
    unsigned was = loop_part(l, LOOP_T_WEB);
    (void)s;
    conn_ready(ud, ev);
    (void)loop_part(l, was);
}

static void on_accept(loop *l, sock_t ls, unsigned ev, void *ud)
{
    http_server *srv = ud;
    int i;
    (void)ev;
    for (i = 0; i < ACCEPT_BATCH; i++) {
        char ip[64];
        uint64_t net;
        int v6;
        sock_t s = sock_accept(ls, ip, sizeof ip);
        conn *c;
        if (s == SOCK_INVALID)
            return;
        srv->accepted++;
        c = calloc(1, sizeof *c);
        if (c == NULL) {
            sock_close(s);
            continue;
        }
        c->srv = srv;
        c->sock = s;
        memcpy(c->ip, ip, sizeof c->ip);
        v6 = sock_ip_net(ip, &net) == 1;
        c->who = ipcount_join(&srv->who, net, v6);
        if (c->who == NULL || !room_for(srv, ip, c->who)) {
            srv->refused++;
            sock_close(s); /* over the cap: refuse without reading */
            ipcount_leave(&srv->who, c->who);
            free(c);
            continue;
        }
        buf_init(&c->in, srv->cfg.max_head + srv->cfg.max_body);
        buf_init(&c->out, srv->cfg.out_limit);
        buf_init(&c->tail, srv->cfg.out_limit);
        c->last_ms = loop_now_ms();
        c->events = LOOP_READ;
        if (loop_add(l, s, LOOP_READ, on_conn, c) != 0) {
            sock_close(s);
            buf_free(&c->in);
            buf_free(&c->out);
            ipcount_leave(&srv->who, c->who);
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
            log_info(TE(server_http_log_too_many_conns),
                     (unsigned long)srv->cfg.max_conns, (unsigned long)fds, (unsigned long)(fds / 2));
            srv->cfg.max_conns = fds / 2;
            /* One address, or one /48, never has all of them. */
            if (srv->cfg.max_conns_per_48 > srv->cfg.max_conns / 2u)
                srv->cfg.max_conns_per_48 = srv->cfg.max_conns / 2u;
            if (srv->cfg.max_conns_per_ip > srv->cfg.max_conns / 2u)
                srv->cfg.max_conns_per_ip = srv->cfg.max_conns / 2u;
        }
    }
    srv->listener = sock_listen(cfg->listen_addr, LISTEN_BACKLOG, bound_port);
    if (srv->listener == SOCK_INVALID || loop_add(l, srv->listener, LOOP_READ, on_accept, srv) != 0) {
        log_error(TE(server_http_log_cannot_listen), cfg->listen_addr);
        if (srv->listener != SOCK_INVALID)
            sock_close(srv->listener);
        free(srv);
        return NULL;
    }
    log_info(TE(server_http_log_listening), cfg->listen_addr);
    return srv;
}

/* Its part of out_total: those who read the same body share that. */
static size_t unread(const conn *c)
{
    return c->out_counted + (c->big != NULL ? c->big->b.len / (size_t)c->big->unread : 0);
}

/* Too much waits to be read: the address that has the most of it (first the
 * /48, then the /64 in it) loses what has waited for longest, until there is
 * room again. Somebody on a slow line has one page under way; to fill the
 * memory takes hundreds. */
static void shed_out(http_server *srv)
{
    const ipcount_who *top = NULL;
    conn *c;
    for (c = srv->all; c; c = c->next)
        c->who->sum = c->who->site->sum = 0;
    for (c = srv->all; c; c = c->next) {
        size_t n = unread(c);
        c->who->sum += n;
        if (c->who->site != c->who)
            c->who->site->sum += n;
    }
    for (c = srv->all; c; c = c->next)
        if (top == NULL || ipcount_cmp(c->who, top, 1) > 0)
            top = c->who;
    while (top != NULL && srv->out_total > srv->cfg.max_out_total - srv->cfg.max_out_total / 8u) {
        conn *old = NULL;
        size_t left = 0;
        for (c = srv->all; c; c = c->next) {
            if (c->who != top)
                continue;
            left++;
            if (unread(c) > 0 && (old == NULL || c->pending_ms < old->pending_ms))
                old = c;
        }
        if (old == NULL)
            return; /* the rest is others': the next pass looks again */
        srv->dropped[HTTP_DROP_MEMORY]++;
        conn_close(old);
        if (left == 1)
            return; /* nobody is in top any more */
    }
}

void http_flush(http_server *srv)
{
    srv->pass_left = PASS_BUDGET;
    if (srv->out_total > srv->cfg.max_out_total)
        shed_out(srv);
    while (srv->graveyard) {
        conn *c = srv->graveyard;
        srv->graveyard = c->grave_next;
        buf_free(&c->in);
        buf_free(&c->out);
        buf_free(&c->tail);
        free(c);
    }
}

static long long later(long long a, long long b) { return a > b ? a : b; }

/* When a request that is still arriving has had enough time. One that came
 * while the answer before it was still being read begins after that. */
static long long in_over(const conn *c)
{
    return later(c->head_start_ms, c->write_ms) + c->srv->cfg.head_timeout_ms +
           (long long)c->in.len * 1000 / MIN_IN_RATE;
}

static long long idle_over(const conn *c)
{
    return later(c->last_ms, c->write_ms) + c->srv->cfg.idle_timeout_ms;
}

/* When whoever reads the output has: no progress for a whole idle period, or
 * on the whole too slow, or (for a stream, whose output never ends) output
 * that has not drained for that long. */
static long long out_over(const conn *c)
{
    long long idle = c->srv->cfg.idle_timeout_ms, stall = c->write_ms + idle, all = c->pending_ms + idle;
    if (c->req == NULL || !c->req->streaming)
        all += (long long)c->sent * 1000 / MIN_OUT_RATE;
    return stall < all ? stall : all;
}

void http_tick(http_server *srv)
{
    long long now = loop_now_ms();
    conn *c, *next;
    for (c = srv->all; c; c = next) {
        next = c->next;
        if (c->dead)
            continue; /* closed by an on_close callback in this sweep */
        /* Applies even while a handler or stream owns the connection. */
        if (queued(c) > 0 && now > out_over(c)) {
            log_limited_info(&srv->slow_log, now, TE(server_http_log_slow_reader), c->ip);
            srv->dropped[HTTP_DROP_SLOW]++;
            conn_close(c);
            continue;
        }
        if (c->hold_ms != 0 && now >= c->hold_ms) {
            c->hold_ms = 0;
            process(c); /* what has come meanwhile */
            continue;
        }
        if (c->req != NULL) {
            /* A handler that never answers must not hold the connection (and
             * its per-address slot) forever. A late answer just frees r. */
            if (!c->req->streaming && srv->cfg.handler_timeout_ms > 0 &&
                now - c->req_ms > srv->cfg.handler_timeout_ms) {
                log_limited(&srv->no_answer_log, LOG_WARN, now, TE(server_http_log_no_answer), c->ip,
                            srv->cfg.handler_timeout_ms);
                conn_close(c);
            }
            continue;
        }
        if (queued(c) > 0)
            continue; /* the last answer is still being read */
        if (c->head_start_ms && now > in_over(c)) {
            srv->dropped[HTTP_DROP_SLOW]++;
            conn_close(c);
        } else if (now > idle_over(c)) {
            conn_close(c);
        }
    }
    http_flush(srv);
}

static void sooner(long long *at, long long limit_over)
{
    if (limit_over + 1 < *at)
        *at = limit_over + 1;
}

/* The limits of http_tick: the first of them that is over. */
int http_wait_ms(const http_server *srv, long long now, int max_ms)
{
    const http_config *f = &srv->cfg;
    long long at = now + max_ms;
    const conn *c;
    for (c = srv->all; c; c = c->next) {
        if (c->dead)
            continue;
        if (queued(c) > 0)
            sooner(&at, out_over(c));
        if (c->hold_ms != 0)
            sooner(&at, c->hold_ms - 1);
        if (c->req != NULL) {
            if (!c->req->streaming && f->handler_timeout_ms > 0)
                sooner(&at, c->req_ms + f->handler_timeout_ms);
            continue;
        }
        if (queued(c) > 0)
            continue;
        if (c->head_start_ms)
            sooner(&at, in_over(c));
        sooner(&at, idle_over(c));
    }
    return at <= now ? 0 : (int)(at - now);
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
    out->max_connections = srv->cfg.max_conns;
    out->accepted = srv->accepted;
    out->refused = srv->refused;
    memcpy(out->dropped, srv->dropped, sizeof out->dropped);
    out->body_bytes = srv->need_total;
    out->out_bytes = srv->out_total;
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
int http_gone(const http_req *r) { return r->c == NULL; }
void http_set_user(http_req *r, void *user) { r->user = user; }
void *http_user(const http_req *r) { return r->user; }
void http_set_lang(http_req *r, text_lang lang) { r->lang = lang; }

void http_set_known(http_req *r)
{
    if (r->c != NULL)
        r->c->known = 1;
}

void http_hold(http_req *r, int ms)
{
    if (r->c != NULL)
        r->c->hold_ms = loop_now_ms() + ms;
}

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

/* A text and a newline; the length. */
static size_t text_line(char *out, size_t cap, const char *text)
{
    int n = snprintf(out, cap, "%s\n", text);
    return n < 0 ? 0 : (size_t)n < cap ? (size_t)n : cap - 1u;
}

http_shared *http_shared_new(buf *b)
{
    http_shared *s = b->err ? NULL : malloc(sizeof *s);
    if (s == NULL)
        return NULL;
    s->refs = 1;
    s->unread = 0;
    s->b = *b;
    buf_init(b, s->b.limit);
    return s;
}

slice http_shared_body(const http_shared *s) { return buf_slice(&s->b); }

void http_shared_free(http_shared *s)
{
    if (s == NULL || --s->refs > 0)
        return;
    buf_free(&s->b);
    free(s);
}

/* s goes out after what is queued, and is kept until then; then after. */
static void put_shared(conn *c, http_shared *s, const char *after)
{
    if (c->big != NULL || s->b.len < SHARE_MIN) {
        buf_put(out_buf(c), s->b.p, s->b.len);
    } else {
        big_set(c, s);
    }
    buf_puts(out_buf(c), after);
}

static int out_err(const conn *c) { return c->out.err || c->tail.err; }

/* The body is body[0..n), or with s: body, s, after. */
static void respond(http_req *r, int status, const char *content_type, const char *extra_headers, const void *body,
                    size_t n, http_shared *s, const char *after)
{
    conn *c = r->c;
    char line[512];
    if (c == NULL || c->dead) {
        free_req(r);
        return;
    }
    if ((content_type && !value_ok(content_type)) || (extra_headers && !headers_ok(extra_headers))) {
        log_limited(&c->srv->header_log, LOG_ERROR, loop_now_ms(), TE(server_http_log_bad_header), (int)r->path.n,
                    r->path.p);
        s = NULL;
        status = 500;
        content_type = "text/plain; charset=utf-8";
        extra_headers = NULL;
        body = line;
        n = text_line(line, sizeof line, TL(r->lang, server_http_bad_header));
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
    buf_put_u64(&c->out, n + (s != NULL ? s->b.len + strlen(after) : 0));
    buf_puts(&c->out, "\r\n");
    if (extra_headers)
        buf_puts(&c->out, extra_headers);
    buf_puts(&c->out, c->keepalive ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n");
    if (!r->head_only && n)
        buf_put(&c->out, body, n);
    if (!r->head_only && s != NULL)
        put_shared(c, s, after);
    c->req = NULL;
    free_req(r);
    if (out_err(c)) {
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

void http_respond(http_req *r, int status, const char *content_type, const char *extra_headers, const void *body,
                  size_t n)
{
    respond(r, status, content_type, extra_headers, body, n, NULL, "");
}

void http_respond_shared(http_req *r, int status, const char *content_type, const char *extra_headers,
                         const char *before, http_shared *s, const char *after)
{
    respond(r, status, content_type, extra_headers, before, strlen(before), s, after);
}

void http_respond_buf(http_req *r, int status, const char *content_type, const char *extra_headers, const buf *b)
{
    if (b->err) {
        char line[512];
        size_t n = text_line(line, sizeof line, TL(r->lang, server_http_too_large));
        http_respond(r, 500, "text/plain; charset=utf-8", NULL, line, n);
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
        log_limited(&c->srv->header_log, LOG_ERROR, loop_now_ms(), TE(server_http_log_bad_stream_header),
                    (int)r->path.n, r->path.p);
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

/* A subscriber that is behind (output still queued) may lag by at most
 * stream_out_limit. One write while caught up may be bigger (a full
 * snapshot), bounded by out_limit. */
static int stream_room(conn *c, size_t n)
{
    size_t behind;
    if (c == NULL || c->dead)
        return -1;
    behind = queued(c);
    if (behind > 0 && behind + n > c->srv->cfg.stream_out_limit) {
        log_limited(&c->srv->behind_log, LOG_WARN, loop_now_ms(), TE(server_http_log_stream_behind), c->ip,
                    (unsigned long)behind);
        c->srv->dropped[HTTP_DROP_SLOW]++;
        conn_close(c); /* runs on_close and frees r */
        return -1;
    }
    out_queue(c);
    return 0;
}

static int stream_sent(conn *c)
{
    if (out_err(c)) {
        log_limited(&c->srv->behind_log, LOG_WARN, loop_now_ms(), TE(server_http_log_stream_overflow), c->ip);
        c->srv->dropped[HTTP_DROP_SLOW]++;
        conn_close(c); /* runs on_close and frees r */
        return -1;
    }
    try_write(c);
    return c->dead ? -1 : 0;
}

int http_stream_write(http_req *r, const void *p, size_t n)
{
    conn *c = r->c;
    if (stream_room(c, n) != 0)
        return -1;
    buf_put(out_buf(c), p, n);
    return stream_sent(c);
}

int http_stream_write_shared(http_req *r, const char *before, http_shared *s, const char *after)
{
    conn *c = r->c;
    if (stream_room(c, strlen(before) + s->b.len + strlen(after)) != 0)
        return -1;
    buf_puts(out_buf(c), before);
    put_shared(c, s, after);
    return stream_sent(c);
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

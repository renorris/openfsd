/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* HTTP/1.1 server on the shared event loop.
 *
 * One request per connection at a time (keep-alive, no pipelined dispatch).
 * The handler runs on the loop thread and must call http_respond() exactly
 * once, either before returning or later (after a worker job finishes), or
 * start a stream with http_stream_begin() and end it with http_stream_end().
 * If the client goes away first, a later http_respond() just frees the
 * request. Request data stays valid until the request is answered.
 *
 * Limits: request head (line + headers), body and queued output are all
 * bounded; chunked request bodies are refused with 411. Whoever takes too long
 * to send or to read is closed. When all places are taken, a newcomer gets the
 * place of the connection that nobody has asked anything on for longest: never
 * one whose answer is being made, nor a stream.
 */
#ifndef OPENFSD_HTTP_HTTP_H
#define OPENFSD_HTTP_HTTP_H

#include <stddef.h>

#include "core/buf.h"
#include "core/slice.h"
#include "core/text.h"
#include "net/loop.h"

typedef struct http_server http_server;
typedef struct http_req http_req;

typedef void (*http_handler)(void *ctx, http_req *r);

typedef struct {
    const char *listen_addr;   /* ":8000" */
    size_t max_head;           /* default 16 KiB */
    size_t max_body;           /* default 1 MiB */
    size_t max_body_total;     /* all bodies that are still arriving, together:
                                  default 8 MiB; above it the largest is refused */
    /* The largest body this request may have (max_body still holds), asked
     * with its head alone, before anything of the body is read. NULL: max_body */
    size_t (*body_max)(void *ctx, const http_req *r);
    size_t out_limit;          /* per connection, default 32 MiB */
    int idle_timeout_ms;       /* keep-alive idle, and how long queued output may
                                  make no progress; default 30 s */
    int head_timeout_ms;       /* time to receive a full request, default 10 s,
                                  and a second more for each 8 KiB of it that came */
    int handler_timeout_ms;    /* close if a handler has not answered, default 60 s;
                                  0 = never (streams are exempt) */
    size_t stream_out_limit;   /* how far a stream subscriber may fall behind,
                                  default 1 MiB; overflow closes it */
    size_t max_out_total;      /* answers that nobody has read yet, together: default
                                  64 MiB, a shared body once; above it the address
                                  with the most loses some */
    size_t max_conns;          /* default 4096, at most half the fd limit. Above it
                                  a new one takes the place of an idle one, or is
                                  closed at accept if there is none */
    size_t max_conns_per_ip;   /* default 1024 (300 people behind one address, with
                                  a few each): the same among those of one address;
                                  IPv6 clients count per /64 */
    size_t max_conns_per_48;   /* default 1024: and among those of an IPv6 /48 */
    const char *trusted_proxy; /* peer IP exempt from the two (a reverse proxy);
                                  NULL = none */
    http_handler handler;
    void *ctx;
} http_config;

void http_config_defaults(http_config *c);
http_server *http_start(const http_config *cfg, loop *l, int *bound_port);
/* Free closed connections. Call after every loop iteration. */
void http_flush(http_server *s);
/* Timeouts. Call about once a second. */
void http_tick(http_server *s);
/* How long the loop may sleep before http_tick has something to do, at most
 * max_ms: a connection that nothing comes from costs one wakeup, when its time
 * is over. */
int http_wait_ms(const http_server *s, long long now_ms, int max_ms);
void http_stop(http_server *s);

enum {
    HTTP_DROP_ROOM,   /* idle, and somebody else needed the place */
    HTTP_DROP_SLOW,   /* sent its request or read its answer too slowly */
    HTTP_DROP_MEMORY, /* max_body_total or max_out_total */
    HTTP_DROPS
};

typedef struct {
    size_t connections;          /* open now */
    size_t max_connections;      /* max_conns, or what the descriptors allow */
    unsigned long long accepted; /* since start */
    unsigned long long refused;  /* closed at accept: no place, and none to make */
    unsigned long long dropped[HTTP_DROPS]; /* closed by the server before their time */
    size_t body_bytes;           /* announced for bodies that are still arriving */
    size_t out_bytes;            /* answers not read yet */
} http_stats;

void http_get_stats(const http_server *s, http_stats *out);
/* Responses sent with this status code (100..599) since start, including
 * the errors the server answers itself and streams (200). */
unsigned long long http_status_count(const http_server *s, int status);

/* ---- request ---- */
slice http_method(const http_req *r);
slice http_path(const http_req *r);   /* raw, without the query */
slice http_query(const http_req *r);  /* after '?', raw */
slice http_body(const http_req *r);
slice http_header(const http_req *r, const char *name); /* case-insensitive; empty if absent */
/* The last header of that name. Use it for headers a proxy appends as a new
 * line (X-Forwarded-For): earlier ones are the client's own. */
slice http_header_last(const http_req *r, const char *name);
const char *http_peer_ip(const http_req *r);
int http_is_head(const http_req *r);
/* The client has left: whatever is answered goes nowhere. */
int http_gone(const http_req *r);
/* Per-request pointer for the handler's own use. */
void http_set_user(http_req *r, void *user);
void *http_user(const http_req *r);
/* What whoever asked reads: the few words this server says itself are in it. English until it is set. */
void http_set_lang(http_req *r, text_lang lang);
/* Whoever asked is signed in: their connection is the last to go for another. */
void http_set_known(http_req *r);
/* Before the answer: nothing more is read from this connection for ms (it was
 * asked to wait, and need not be asked again at once). It is also the first to go. */
void http_hold(http_req *r, int ms);

/* ---- response ---- */
/* extra_headers: zero or more "Name: value\r\n" lines, or NULL. A
 * content_type or header line with CR, LF or other control characters is
 * refused: the client gets a 500 instead (no header injection). */
void http_respond(http_req *r, int status, const char *content_type, const char *extra_headers, const void *body,
                  size_t n);
void http_respond_buf(http_req *r, int status, const char *content_type, const char *extra_headers, const buf *b);

/* A large body that many answers share: it is in memory once, however many are
 * still being read. Loop thread. */
typedef struct http_shared http_shared;
/* Takes what is in b, which is empty then. NULL: no memory, or b->err. */
http_shared *http_shared_new(buf *b);
slice http_shared_body(const http_shared *s);
/* The owner has no more use for it: it goes with the last answer. NULL is allowed. */
void http_shared_free(http_shared *s);
/* http_respond with the body: before, s, after. */
void http_respond_shared(http_req *r, int status, const char *content_type, const char *extra_headers,
                         const char *before, http_shared *s, const char *after);

/* Streaming (Server-Sent Events). on_close runs if the client disconnects,
 * stops reading, or falls stream_out_limit behind; after it the request is
 * gone (do not end it). Returns -1 (r still yours to answer) if the client
 * already left or the headers are malformed. */
int http_stream_begin(http_req *r, const char *content_type, const char *extra_headers,
                      void (*on_close)(void *ud), void *ud);
/* 0, or -1 if the connection is gone (on_close has run or will run). */
int http_stream_write(http_req *r, const void *p, size_t n);
int http_stream_write_shared(http_req *r, const char *before, http_shared *s, const char *after);
void http_stream_end(http_req *r);

/* ---- helpers ---- */
/* Value of `key` in an application/x-www-form-urlencoded string (query or
 * body), percent-decoded into out ('+' is a space). The first occurrence
 * wins. 0 if present; -1 if absent, too long, badly encoded or containing
 * NUL, and then out is "" (if cap > 0). */
int http_form_get(slice form, const char *key, char *out, size_t cap);
/* Cookie value by name, raw (not decoded); the first occurrence wins. 0 if
 * present; -1 if absent or too long, and then out is "" (if cap > 0). */
int http_cookie_get(const http_req *r, const char *name, char *out, size_t cap);
/* Append HTML-escaped text. */
void html_put(buf *b, const char *s);
void html_put_n(buf *b, const char *s, size_t n);
/* Append URL-encoded (form) text. */
void url_put(buf *b, const char *s);

#endif

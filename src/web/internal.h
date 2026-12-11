/* Shared between the web layer's files. */
#ifndef OPENFSD_WEB_INTERNAL_H
#define OPENFSD_WEB_INTERNAL_H

#include "web/web.h"

#include "core/buf.h"
#include "proto/fsd.h"

#define SESSION_COOKIE "ofsd_session"
#define SESSION_TTL (30LL * 24 * 3600)
#define LIST_PAGE 50
#define MAX_TOKENS 64
#define LIVE_MAX_DIRTY 2048

typedef struct live_sub live_sub;

struct web {
    web_deps dep;
    /* datafeed cache */
    buf feed;
    unsigned long feed_gen;
    long long feed_ms;
    int feed_valid;
    /* live stream */
    live_sub *subs;
    size_t n_subs;
    char (*dirty)[16];
    size_t n_dirty;
    char (*gone)[16];
    size_t n_gone;
    int overflow;
    long long last_ping_ms;
};

/* The viewer: who is making the request. */
typedef struct {
    int authed;
    db_user u;
    int via_session;           /* cookie session (CSRF applies) */
    unsigned char sid_hash[32];
    char csrf[65];             /* hex of the session's CSRF secret */
} viewer;

typedef struct wreq wreq;
typedef void (*wreq_fn)(wreq *q);

/* One in-flight request that needs a worker. The job must stay first. */
struct wreq {
    job j;
    web *w;
    http_req *r;
    viewer v;
    char cookie_sid[64];       /* raw session id from the cookie, if any */
    char bearer[2048];         /* raw bearer token, if any */
    wreq_fn work;              /* worker: after auth resolution */
    wreq_fn finish;            /* loop: render and respond */
    /* scratch shared by endpoints */
    int status;
    int rc;
    int cid;
    long long id;
    int disconnect_cid;
    char msg[256];
    char str[2048];
    char str2[256];
    db_user user;
    db_user users[LIST_PAGE];
    int n, total, page;
    db_token toks[MAX_TOKENS];
    buf out;
};

/* web.c */
wreq *wreq_new(web *w, http_req *r, wreq_fn work, wreq_fn finish);
void wreq_submit(wreq *q);
void wreq_free(wreq *q);
int viewer_at_least(const viewer *v, int rating);
void respond_json(http_req *r, int status, const buf *b);
void respond_api_error(http_req *r, int status, const char *msg);
void respond_api_ok(http_req *r, int status, const buf *data); /* data = JSON value, or NULL for null */
void respond_text(http_req *r, int status, const char *text);
void respond_redirect(http_req *r, const char *location, const char *extra_headers);
void put_rfc3339(buf *b, long long unix_s);
long long now_unix(void);
int path_param_int(slice path, const char *prefix, int *out);
int body_is_json(const http_req *r);
int form_or_json(const http_req *r, const char *key, char *out, size_t cap);

/* api.c */
int api_route(web *w, http_req *r);
/* data.c */
int data_route(web *w, http_req *r);
void live_on_event(void *ctx, fsd_event ev, const fsd_online *o);
void live_tick(web *w);
void live_free(web *w);
void put_online_json(buf *b, const fsd_online *o, const char *server_ident);
/* pages.c */
int pages_route(web *w, http_req *r);
/* assets.c */
int assets_route(http_req *r);

#endif

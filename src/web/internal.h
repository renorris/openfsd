/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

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
#define MAX_TOKENS_PER_USER 50
#define WEB_PLAN_FIELDS 15       /* a flight plan's fields (plans.c) */
#define WEB_PLANS_PER_ACCOUNT 32 /* stored plans an account may hold */
#define RATE_SLOTS 2048
#define RATE_BURST 10.0          /* password attempts per IP ... */
#define RATE_PER_SEC (10.0 / 60) /* ... refilled at 10 per minute */
#define MAX_PASSWORD_JOBS 16     /* bcrypt requests in flight from the web */
#define LIVE_MAX_PER_IP 8
#define PURGE_EVERY_MS (3600LL * 1000) /* expired sessions (and tokens) */

/* Sent with every response the web layer makes. */
#define NOSNIFF "X-Content-Type-Options: nosniff\r\n"

/* A client that left: the delta names it by callsign (v1.0) and by id. */
typedef struct {
    unsigned long long id;
    char callsign[16];
} live_gone;

typedef struct live_sub live_sub;

/* One client key's password-attempt budget (token bucket). */
typedef struct {
    char ip[64];
    double tokens;
    long long last_ms;
} rate_slot;

struct web {
    web_deps dep;
    /* datafeed cache */
    buf feed;
    unsigned long feed_gen;
    long long feed_ms;
    int feed_valid;
    /* live snapshot cache: /api/v1/online and each new live subscriber */
    buf snap;
    unsigned long snap_gen;
    long long snap_ms;
    int snap_valid;
    int snap_tracked; /* every change since the snapshot is still queued below */
    /* live stream */
    live_sub *subs;
    size_t n_subs;
    unsigned long long *dirty; /* session ids: callsigns are not unique */
    size_t n_dirty;
    live_gone *gone;
    size_t n_gone;
    int overflow;
    long long last_ping_ms;
    /* password rate limiting (loop thread) */
    rate_slot rate[RATE_SLOTS];
    rate_slot rate_overflow; /* shared by keys that find the table full */
    int pw_inflight;
    /* periodic purge of expired rows */
    long long last_purge_ms;
    int purge_inflight;
    /* operations */
    http_server *http;
    long long started_unix;
};

/* The viewer: who is making the request. */
typedef struct {
    int authed;
    store_user u;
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
    int pw_job;                /* counted in web.pw_inflight */
    /* scratch shared by endpoints */
    int status;
    int rc;
    int cid;
    long long id;
    int disconnect_cid;
    char msg[256];
    char str[2048];
    char str2[256];
    store_user user;
    store_user users[LIST_PAGE];
    int n, total, page;
    store_token toks[MAX_TOKENS];
    store_flightplan fps[WEB_PLANS_PER_ACCOUNT];
    void *extra; /* an endpoint's own malloc'd scratch, freed with the request */
    buf out;
};

/* plans.c: prefiled flight plans. The fields of a plan, in FSD order, by
 * their API and form names. compose: callsign and fields (each
 * NUL-terminated) -> the stored text (store_flightplan.plan), checked with
 * the v2 and FSD plan rules (departure and arrival required); 0, or -1
 * with *why. fields: the stored text back, each field NUL-terminated in
 * text (cap: 2 * STORE_PLAN_MAX + WEB_PLAN_FIELDS holds any). */
extern const char *const web_plan_names[WEB_PLAN_FIELDS];
int web_plan_compose(const char *callsign, const char *const fields[WEB_PLAN_FIELDS], char *out, size_t cap,
                     const char **why);
int web_plan_fields(const char *callsign, const char *plan, char *text, size_t cap, const char *out[WEB_PLAN_FIELDS]);
/* The viewer's plans still within their relink window into q->fps, q->n
 * (worker). 0 or -1. */
int web_plans_load(wreq *q);

/* web.c */
wreq *wreq_new(web *w, http_req *r, wreq_fn work, wreq_fn finish);
void wreq_submit(wreq *q);
void wreq_free(wreq *q);
int viewer_at_least(const viewer *v, int rating);
/* NULL if pw fits the password policy (8 to 72 bytes), else a message. */
const char *password_problem(const char *pw);
/* May the viewer edit/delete target? Admins: anyone. Others: themselves or
 * users rated strictly below them. */
int viewer_can_manage(const viewer *v, const store_user *target);
/* May the viewer disconnect this online client? Same rule as
 * viewer_can_manage, by the account's highest rating. */
int viewer_can_kick(const viewer *v, int cid, int max_rating);
/* Client address, honoring the trusted proxy. */
void client_ip(const web *w, const http_req *r, char out[64]);
/* The key per-client limits use: the address for IPv4, its /64 for IPv6
 * (one subscriber usually holds a whole /64). */
void client_key(const web *w, const http_req *r, char out[64]);
void ip_key(const char *ip, char out[64]);
/* 0 if an administrator may store value under key: only the documented
 * settings (never the JWT secret), single-line where the value ends up in
 * FSD or servers.txt fields, and an http(s) base URL. */
int setting_allowed(const char *key, const char *value);
/* Password endpoints: 1 if this client may try now (consumes a token). */
int rate_allow(web *w, const http_req *r);
int rate_allow_key(web *w, const char *key, long long now_ms);
/* Start a job that verifies a password: rate limited per client IP and
 * capped in flight. When refused it responds itself (429 with json_429 as
 * the body, or plain text if NULL; 503 when busy) and returns 0. */
int start_password_job(web *w, http_req *r, wreq_fn work, wreq_fn finish, const char *json_429);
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
/* Kick and message targets: a callsign, or "#" and a session id in hex (an
 * "id" field, which wins over "callsign": v2 callsigns are not unique).
 * Reads both fields into out (cap >= 18). 0 if one was given. */
int target_read(const http_req *r, char *out, size_t cap);
int target_find(web *w, const char *target, fsd_online *o);
int target_kick(web *w, const char *target, const char *reason);
int target_message(web *w, const char *target, const char *text);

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
/* Answer with a page that only says something: title (a few words), text. */
void pages_note(web *w, http_req *r, int status, const char *title, const char *text);
/* ops.c: /healthz, /readyz, /metrics */
int ops_route(web *w, http_req *r);
/* assets.c */
int assets_route(http_req *r);
const char *asset_url(const char *path); /* "/static/x" -> "/static/x?v=<hash>" */

#endif

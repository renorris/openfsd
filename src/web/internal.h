/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Shared between the web layer's files. */
#ifndef OPENFSD_WEB_INTERNAL_H
#define OPENFSD_WEB_INTERNAL_H

#include "web/web.h"

#include "core/buf.h"
#include "core/text.h"
#include "net/gate.h"
#include "net/ipbudget.h"
#include "net/ipcount.h"
#include "proto/fsd.h"

#define SESSION_COOKIE "ofsd_session"
#define LANGUAGE_COOKIE "ofsd_language" /* a language's tag, for who is not signed in */
#define SESSION_TTL (30LL * 24 * 3600)
#define LIST_PAGE 50
#define MAX_TOKENS 64
#define LIVE_MAX_DIRTY 2048
#define MAX_TOKENS_PER_USER 50
#define WEB_PLAN_FIELDS 15       /* a flight plan's fields (plans.c) */
#define WEB_PLANS_PER_ACCOUNT 32 /* stored plans an account may hold */
#define PASSWORD_BURST 10        /* wrong passwords from one address ... */
#define PASSWORD_PER_MINUTE 10   /* ... and as many more a minute (net/pwguard.h) */
/* Password checks from the web at the workers, where they take turns with the 8
 * of the logins, and waiting: as many as logins may, so that 300 people who sign
 * in at once all get in. With one thread for them the last of so many waits for
 * 13 s, or 40 s while the logins keep that thread busy too, within the 60 s that
 * a page may take. Whoever has signed in from that address before goes first. */
#define MAX_PASSWORD_JOBS 4
#define MAX_PASSWORD_WAITING 256
#define LIVE_MAX_SUBS 1024       /* one address may have them all while nobody else wants one: live_place */
#define SESSIONS_PER_ACCOUNT 100 /* web sessions; a sign-in above it signs out the oldest */
#define WORK_WAIT 512            /* requests that wait for a worker (limits.c), each up to 64 KiB */
#define OPS_STATS_MS 250         /* so old may /readyz's statistics be */
#define PURGE_EVERY_MS (3600LL * 1000) /* expired sessions (and tokens) */

/* Sent with every response the web layer makes. */
#define NOSNIFF "X-Content-Type-Options: nosniff\r\n"

/* A client that left: the delta names it by callsign (v1.0) and by id. */
typedef struct {
    unsigned long long id;
    char callsign[16];
} live_gone;

typedef struct live_sub live_sub;

/* The queue in front of the workers (limits.c). */
typedef struct {
    struct wreq *head, *tail;
    unsigned waiting, max_waiting;
    unsigned running, max_running;
    unsigned long long turn; /* of the one that began last */
} work_queue;

/* What each address may ask for (limits.c): an allowance for each kind, so that
 * who uses up one of them takes nothing else from the others at that address. */
enum {
    WEB_ASK_PAGE,  /* pages, and the API */
    WEB_ASK_PART,  /* what a page loads by itself: styles, script, live stream */
    WEB_ASK_FEED,  /* what programs ask for again and again: the feeds, who is online */
    WEB_ASK_PROBE, /* a monitor: /healthz, /readyz */
    WEB_ASKS
};
typedef struct {
    ipbudget net, site; /* sock_ip_net; and for IPv6 the /48 */
} web_asks;

/* The overview's two tables as everybody but a supervisor sees them. */
typedef struct {
    buf b;
    long long ms;
} tables_cache;

struct web {
    web_deps dep;
    web_asks asks[WEB_ASKS];
    work_queue work;
    unsigned long long refused_rate, refused_busy; /* 429 for the first, 503 for a full queue */
    tables_cache tables[TEXT_LANGS];
    /* datafeed cache */
    http_shared *feed;
    unsigned long feed_gen;
    long long feed_ms;
    /* live snapshot cache: /api/v1/online and each new live subscriber */
    http_shared *snap;
    unsigned long snap_gen;
    long long snap_ms;
    int snap_tracked; /* every change since the snapshot is still queued below */
    /* live stream */
    live_sub *subs;
    size_t n_subs, max_subs;
    ipcount watching;        /* how many each address has */
    unsigned long long *dirty; /* session ids: callsigns are not unique */
    size_t n_dirty;
    live_gone *gone;
    size_t n_gone;
    int overflow;
    long long last_ping_ms;
    long long live_ms;       /* the last live_tick */
    /* password rate limiting (loop thread) */
    pwguard *guard;          /* who may try a password: dep.guard, or own_guard */
    pwguard *own_guard;
    jobgate *pw_gate;        /* password checks: MAX_PASSWORD_JOBS, MAX_PASSWORD_WAITING */
    /* periodic purge of expired rows */
    long long last_purge_ms;
    int purge_inflight;
    /* operations */
    http_server *http;
    long long started_unix;
    buf ops_stats;           /* the part of /readyz that costs a walk over all sessions */
    long long ops_stats_ms;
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

/* One in-flight request that needs a worker. The job must stay first. A
 * request without a password has only the workers' part of it (g.base). */
struct wreq {
    gate_job g;
    web *w;
    http_req *r;
    viewer v;
    text_lang lang;            /* what the viewer reads: every text of the answer is in it */
    int lang_chosen;           /* by the viewer: their account's, or the cookie's */
    int lang_kept;             /* the account has it */
    char cookie_sid[64];       /* raw session id from the cookie, if any */
    char bearer[2048];         /* raw bearer token, if any */
    wreq_fn work;              /* worker: after auth resolution */
    wreq_fn finish;            /* loop: render and respond */
    int pw_job;                /* through web.pw_gate; work asks web_password */
    pwg_try guard;             /* with pw_job: the limits on attempts, and ... */
    int pw_outcome;            /* ... what web_password said: PWG_RIGHT or PWG_WRONG; 0: nothing */
    void (*too_many)(buf *b, text_lang lang, int verdict); /* too_many_fn */
    struct {
        fsd_auth_state state;
        int rc, cid, below;
        char text[256];
    } pw;                      /* web_password's */
    /* scratch shared by endpoints */
    int status;
    int rc;
    int cid;
    long long id;
    int gone_cid;              /* cid (0: none) was changed, or deleted: account_gone */
    unsigned gone_epoch;       /* v2srv_account_changed's: its token_epoch now */
    int gone_why;              /* V2SRV_ACCOUNT_* */
    int new_language;          /* cid (0: none) has the language str2 now: its clients are told */
    text_ref why;              /* why it was not done: at the top of the page, or the API's "err" */
    const char *store_why;     /* instead of why: store_unavailable()'s own text */
    text_ref title;            /* pages_note */
    int refresh_s;             /* the page looks again by itself after this long; 0: it does not */
    char str[2048];
    char str2[256];
    store_user user;
    store_user users[LIST_PAGE];
    int n, total, page;
    store_token toks[MAX_TOKENS];
    store_flightplan fps[WEB_PLANS_PER_ACCOUNT];
    void *extra; /* an endpoint's own malloc'd scratch, freed with the request */
    buf out;
    /* limits.c */
    wreq *next;
    uint64_t net, site;      /* whose it is (sock_ip_net), and the /48 it is in */
    int v6;
    unsigned long long turn; /* one of its site has the next: the lowest */
    unsigned long long net_turn; /* and among those of the site this one: the lowest */
    int counted;             /* one of work.running */
};

/* plans.c: prefiled flight plans. The fields of a plan, in FSD order, by
 * their API and form names. compose: callsign and fields (each
 * NUL-terminated) -> the stored text (store_flightplan.plan), checked with
 * the v2 and FSD plan rules (departure and arrival required); 0, or -1
 * with *why, a text. fields: the stored text back, each field NUL-terminated in
 * text (cap: 2 * STORE_PLAN_MAX + WEB_PLAN_FIELDS holds any). */
extern const char *const web_plan_names[WEB_PLAN_FIELDS];
int web_plan_compose(const char *callsign, const char *const fields[WEB_PLAN_FIELDS], char *out, size_t cap,
                     text_ref *why);
int web_plan_fields(const char *callsign, const char *plan, char *text, size_t cap, const char *out[WEB_PLAN_FIELDS]);
/* The viewer's plans still within their relink window into q->fps, q->n
 * (worker). 0 or -1. */
int web_plans_load(wreq *q);

/* limits.c */
void web_limits_init(web *w, uint64_t seed);
void web_limits_free(web *w);
void web_limits_tick(web *w, long long now_ms);
/* May this client ask for this now? 0: it was answered with 429. */
int web_admit(web *w, http_req *r);
/* The same for so many units of one kind (limits.c says what they are). */
int web_charge(web *w, http_req *r, int kind, unsigned cost);
/* The worker is done with this request: the next one's turn. */
void web_work_done(web *w, wreq *done);

/* web.c */
wreq *wreq_new(web *w, http_req *r, wreq_fn work, wreq_fn finish);
/* Runs work on a worker, then finish. Too many wait: it is answered with 503.
 * q may be gone afterwards. */
void wreq_submit(wreq *q);
void wreq_free(wreq *q);
int viewer_at_least(const viewer *v, int rating);
/* Does pw fit the password policy (8 to 72 bytes)? */
int password_ok(const char *pw);
/* What the sender of a request reads, as far as the request itself says: the
 * cookie's language, or the browser's. For answers without a wreq, and where
 * a wreq begins; the account's choice comes before both (resolve_viewer).
 * The API answers in English: programs compare its texts. *chosen (may be
 * NULL): it is the cookie's. */
text_lang request_lang(const http_req *r, int *chosen);
/* The browser's language alone, or English. */
text_lang browser_lang(const http_req *r);
void language_tag(text_lang l, char *out); /* STORE_LANGUAGE_MAX bytes */
/* An account was changed so that whoever is online with it has to go (q->gone_*):
 * they do, on every server of the network, and no resume token from before
 * counts. Loop thread. */
void account_gone(wreq *q);
/* The epoch of a deletion is so much later than the account's last one that was
 * seen: there may have been another change right before. (Less than
 * FSD_EPOCHS_LATER.) */
#define ACCOUNT_DELETED_STEP 512u
/* Saves q->user, which was `was` when this request read it. A password takes a
 * while to hash, and somebody else may have changed the account meanwhile: what
 * this request leaves alone is as they left it, so nobody's suspension is
 * undone. Whoever has the account then goes (q->gone_*) if its password was
 * changed or its rating is lower. 0, -1, or ACCOUNT_REFUSED: by now the viewer
 * may not change it. Worker thread. */
#define ACCOUNT_REFUSED 1
int account_save(wreq *q, const store_user *was, int pw_changed);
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
/* Writes the JSON body of a 429 answer. verdict: why (net/pwguard.h):
 * PWG_ADDRESS, PWG_ACCOUNT or PWG_TOO_OFTEN. */
typedef void (*too_many_fn)(buf *b, text_lang lang, int verdict);
/* Start a job that verifies the password of cid (0: the request does not say
 * whose, and work answers that): within the limits on attempts for each address
 * and account (net/pwguard.h), and capped in flight. When refused it responds
 * itself (429 with too_many's body, or a page if NULL; 503 when busy). work asks
 * web_password, and may be called twice. */
int start_password_job(web *w, http_req *r, int cid, wreq_fn work, wreq_fn finish, too_many_fn too_many);
/* The same for a request that a worker has looked at already, from its finish. */
void ask_password(wreq *q, int cid, wreq_fn work, wreq_fn finish);
/* For work: auth_password (app/auth.h). 0 or < 0: the answer. > 0: there is none
 * yet, so work returns, having changed nothing. It is called again after the
 * check, and has to ask for the same account and password again. pw: at most 255
 * bytes. */
int web_password(wreq *q, int cid, const char *pw, int below, store_user *u);
void respond_json(http_req *r, int status, const buf *b);
void put_api_error(buf *b, const char *msg);
void respond_api_error(http_req *r, int status, const char *msg);
void respond_api_ok(http_req *r, int status, const buf *data); /* data = JSON value, or NULL for null */
/* One line of plain text. headers: NOSNIFF, and more. */
void respond_text(http_req *r, int status, const char *headers, const char *text);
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
/* reason "": a supervisor did it, in the client's language. */
int target_kick(web *w, const char *target, const char *reason);
int target_message(web *w, const char *target, const char *text);

/* api.c */
int api_route(web *w, http_req *r);
/* data.c */
int data_route(web *w, http_req *r);
void live_on_event(void *ctx, fsd_event ev, const fsd_online *o);
void live_tick(web *w);
int live_wait_ms(const web *w, long long now, int max_ms);
void live_free(web *w);
/* How large the two shared answers are now (0: not made yet). */
size_t web_feed_bytes(const web *w);
size_t web_snapshot_bytes(const web *w);
void put_online_json(buf *b, const fsd_online *o, const char *server_ident);
/* pages.c */
int pages_route(web *w, http_req *r);
void pages_tick(web *w, long long now_ms);
void pages_free(web *w);
/* Answer with a page that only says something: title (a few words), text. */
void pages_note(web *w, http_req *r, int status, text_ref title, text_ref text);
/* ops.c: /healthz, /readyz, /metrics */
int ops_route(web *w, http_req *r);
int ip_is_loopback(const char *ip);
/* assets.c */
int assets_route(http_req *r);
const char *asset_url(const char *path); /* "/static/x" -> "/static/x?v=<hash>" */

#endif

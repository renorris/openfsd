/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* JSON API v1. Request/response shapes match main's web/ handlers so existing
 * tools keep working; new endpoints are documented in docs/http-api.md.
 */
#include <stdlib.h>
#include <string.h>

#include "core/json.h"
#include "text/web.h"
#include "v2/msg.h"
#include "web/internal.h"

#define MAX_TOKS 256

/* ---- shared plumbing ---- */

/* Why it failed (fail, fail_store), in the caller's language. */
static const char *why_text(const wreq *q)
{
    if (q->store_why != NULL)
        return q->store_why;
    return q->why != NULL ? text_get(q->lang, q->why) : TL(q->lang, web_api_internal);
}

static void api_finish(wreq *q)
{
    account_gone(q);
    if (q->new_language > 0 && q->w->dep.v2 != NULL)
        v2srv_account_language(q->w->dep.v2, q->new_language, q->str2);
    if (q->status >= 200 && q->status < 300)
        respond_api_ok(q->r, q->status, q->out.len ? &q->out : NULL);
    else if ((q->status == 0 || q->status == 500) && store_unavailable(q->w->dep.d))
        respond_api_error(q->r, 503, store_unavailable(q->w->dep.d)); /* a cluster without a majority */
    else
        respond_api_error(q->r, q->status ? q->status : 500, why_text(q));
    wreq_free(q);
}

/* install.sh (api_err) tells some of these texts apart by words in them:
 * locale/en.toml says at each what has to stay. */
static void fail(wreq *q, int status, text_ref why)
{
    q->status = status;
    q->why = why;
}

/* 503 when that is what it was: a cluster without a majority. */
static int fail_store(wreq *q)
{
    q->store_why = store_unavailable(q->w->dep.d);
    if (q->store_why == NULL)
        return 0;
    q->status = 503;
    return 1;
}

/* Bearer auth gate, with main's messages. */
static int require(wreq *q, int rating)
{
    if (q->bearer[0] == '\0') {
        fail(q, 400, TR(web_api_no_bearer));
        return 0;
    }
    if (!q->v.authed) {
        /* An API token is looked up in the store, and its use noted there:
         * when that cannot be, nobody can say that the token is bad. */
        if (auth_looks_like_jwt(slice_cstr(q->bearer)) || !fail_store(q))
            fail(q, 401, TR(web_api_bad_bearer));
        return 0;
    }
    if (q->v.u.network_rating < rating) {
        fail(q, 403, TR(web_api_forbidden));
        return 0;
    }
    return 1;
}

static int parse_body(wreq *q, json_tok *t)
{
    if (json_parse(http_body(q->r), t, MAX_TOKS) < 0 || t[0].kind != JSON_OBJECT) {
        fail(q, 400, TR(web_api_invalid_json));
        return -1;
    }
    return 0;
}

static int get_int(const json_tok *t, const char *key, int64_t min, int64_t max, int64_t *out)
{
    int i = json_get(t, 0, key);
    return i < 0 ? 1 : json_int(&t[i], min, max, out) == 0 ? 0 : -1; /* 1 = absent, -1 = bad */
}

static int get_str(const json_tok *t, const char *key, char *out, size_t cap)
{
    int i = json_get(t, 0, key);
    if (i < 0 || t[i].kind == JSON_NULL)
        return 1;
    return json_string(&t[i], out, cap) == 0 ? 0 : -1;
}

static void put_user(buf *b, const store_user *u, int with_meta)
{
    buf_puts(b, "{\"cid\":");
    buf_put_i64(b, u->cid);
    buf_puts(b, ",\"first_name\":");
    json_put_string(b, u->first_name);
    buf_puts(b, ",\"last_name\":");
    json_put_string(b, u->last_name);
    buf_puts(b, ",\"network_rating\":");
    buf_put_i64(b, u->network_rating);
    if (with_meta) {
        buf_puts(b, ",\"email\":");
        json_put_string(b, u->email);
        buf_puts(b, ",\"pilot_rating\":");
        buf_put_i64(b, u->pilot_rating);
        buf_puts(b, ",\"created_at\":\"");
        put_rfc3339(b, u->created_at);
        buf_puts(b, "\",\"updated_at\":\"");
        put_rfc3339(b, u->updated_at);
        buf_putc(b, '"');
    }
    buf_putc(b, '}');
}

static int sign(wreq *q, const char *type, const store_user *u, long long ttl, buf *out)
{
    char key[129];
    auth_claims c;
    memset(&c, 0, sizeof c);
    memcpy(c.token_type, type, strlen(type) + 1);
    c.cid = u->cid;
    memcpy(c.first_name, u->first_name, sizeof c.first_name);
    memcpy(c.last_name, u->last_name, sizeof c.last_name);
    c.network_rating = u->network_rating;
    c.epoch = u->token_epoch;
    settings_jwt_secret(q->w->dep.s, key);
    return auth_jwt_sign(key, &c, now_unix(), ttl, out);
}

/* ---- POST /api/v1/fsd-jwt (and /j): FSD login token ---- */

static void fsdjwt_finish(wreq *q)
{
    buf b;
    buf_init(&b, 4096);
    if (q->status == 200) {
        buf_puts(&b, "{\"success\":true,\"token\":");
        buf_put(&b, q->out.p, q->out.len);
        buf_putc(&b, '}');
    } else {
        buf_puts(&b, "{\"success\":false,\"error_msg\":");
        json_put_string(&b, why_text(q));
        buf_putc(&b, '}');
    }
    respond_json(q->r, q->status, &b);
    buf_free(&b);
    wreq_free(q);
}

static void fsdjwt_too_many(buf *b, text_lang lang, int account)
{
    buf_puts(b, "{\"success\":false,\"error_msg\":");
    json_put_string(b, account ? TL(lang, web_api_fsd_jwt_guessed) : TL(lang, web_api_fsd_jwt_too_many));
    buf_putc(b, '}');
}

/* Whose password it is; 0: it does not say. */
static int fsdjwt_cid(const http_req *r)
{
    char cid_s[32];
    int cid;
    return form_or_json(r, "cid", cid_s, sizeof cid_s) == 0 && slice_to_int(slice_cstr(cid_s), 1, 2147483647, &cid) == 0
               ? cid
               : 0;
}

static void fsdjwt_work(wreq *q)
{
    char pw[256];
    int cid = q->guard.cid, rc; /* cid: fsdjwt_cid's */
    buf tok;
    if (cid == 0 || form_or_json(q->r, "password", pw, sizeof pw) != 0) {
        fail(q, 400, TR(web_api_fsd_jwt_invalid_cid));
        return;
    }
    /* main issued this token without checking the password; we check it. */
    if ((rc = web_password(q, cid, pw, 0, &q->user)) != 0) {
        if (rc < 0 && !fail_store(q))
            fail(q, rc == AUTH_WRONG ? 401 : 500, rc == AUTH_WRONG ? TR(web_api_fsd_jwt_wrong) : TR(web_api_fsd_jwt_internal));
        return;
    }
    if (q->user.network_rating <= FSD_RATING_SUSPENDED) {
        fail(q, 403, TR(web_api_fsd_jwt_suspended));
        return;
    }
    buf_init(&tok, 4096);
    if (sign(q, "fsd", &q->user, 300, &tok) != 0) {
        buf_free(&tok);
        fail(q, 500, TR(web_api_fsd_jwt_internal));
        return;
    }
    json_put_string_n(&q->out, tok.p, tok.len);
    buf_free(&tok);
    q->status = 200;
}

/* ---- POST /api/v1/auth/login, /auth/refresh ---- */

static void login_too_many(buf *b, text_lang lang, int account)
{
    put_api_error(b, account ? TL(lang, web_api_guessed) : TL(lang, web_api_too_many));
}

/* Whose password it is; 0: it does not say. */
static int login_cid(const http_req *r)
{
    json_tok t[MAX_TOKS];
    int64_t cid;
    if (json_parse(http_body(r), t, MAX_TOKS) < 0 || t[0].kind != JSON_OBJECT ||
        get_int(t, "cid", 1, 2147483647, &cid) != 0)
        return 0;
    return (int)cid;
}

static void login_work(wreq *q)
{
    json_tok t[MAX_TOKS];
    char pw[256];
    int remember = 0, i, rc, cid = q->guard.cid; /* cid: login_cid's */
    buf a, rf;
    if (parse_body(q, t) != 0)
        return;
    if (cid == 0 || get_str(t, "password", pw, sizeof pw) != 0) {
        fail(q, 400, TR(web_api_invalid_json));
        return;
    }
    i = json_get(t, 0, "remember_me");
    if (i >= 0)
        json_bool(&t[i], &remember);
    if ((rc = web_password(q, cid, pw, FSD_RATING_OBSERVER, &q->user)) != 0) {
        if (rc < 0 && !fail_store(q))
            fail(q, rc == AUTH_WRONG ? 401 : 500, rc == AUTH_WRONG ? TR(web_api_login_wrong) : TR(web_api_internal));
        return;
    }
    buf_init(&a, 4096);
    buf_init(&rf, 4096);
    if (sign(q, "access", &q->user, 15 * 60, &a) != 0 ||
        sign(q, "refresh", &q->user, remember ? 30LL * 24 * 3600 : 24LL * 3600, &rf) != 0) {
        fail(q, 500, TR(web_api_internal));
    } else {
        buf_puts(&q->out, "{\"access_token\":");
        json_put_string_n(&q->out, a.p, a.len);
        buf_puts(&q->out, ",\"refresh_token\":");
        json_put_string_n(&q->out, rf.p, rf.len);
        buf_putc(&q->out, '}');
        q->status = 200;
    }
    buf_free(&a);
    buf_free(&rf);
}

static void refresh_work(wreq *q)
{
    json_tok t[MAX_TOKS];
    char tok[2048], key[129];
    auth_claims c;
    buf a;
    if (parse_body(q, t) != 0)
        return;
    if (get_str(t, "refresh_token", tok, sizeof tok) != 0) {
        fail(q, 400, TR(web_api_invalid_json));
        return;
    }
    settings_jwt_secret(q->w->dep.s, key);
    if (auth_jwt_verify(key, slice_cstr(tok), now_unix(), &c) != 0 || strcmp(c.token_type, "refresh") != 0 ||
        store_user_get(q->w->dep.d, c.cid, &q->user) != 0 || q->user.token_epoch != c.epoch ||
        q->user.network_rating < FSD_RATING_OBSERVER) {
        fail(q, 401, TR(web_api_bad_refresh_token));
        return;
    }
    buf_init(&a, 4096);
    if (sign(q, "access", &q->user, 15 * 60, &a) != 0) {
        fail(q, 500, TR(web_api_internal));
    } else {
        buf_puts(&q->out, "{\"access_token\":");
        json_put_string_n(&q->out, a.p, a.len);
        buf_putc(&q->out, '}');
        q->status = 200;
    }
    buf_free(&a);
}

/* ---- users ---- */

static void user_load_work(wreq *q)
{
    json_tok t[MAX_TOKS];
    int64_t cid;
    if (!require(q, FSD_RATING_INACTIVE) || parse_body(q, t) != 0)
        return;
    if (get_int(t, "cid", 1, 2147483647, &cid) != 0) {
        fail(q, 400, TR(web_api_invalid_json));
        return;
    }
    if (cid != q->v.u.cid && q->v.u.network_rating < FSD_RATING_SUPERVISOR) {
        fail(q, 403, TR(web_api_forbidden));
        return;
    }
    if (store_user_get(q->w->dep.d, (int)cid, &q->user) != 0) {
        fail(q, 404, TR(web_api_not_found));
        return;
    }
    put_user(&q->out, &q->user, 0);
    q->status = 200;
}

/* Apply optional fields from t to u. Returns 0, or fails q. Sets
 * *pw_changed. Enforces: an editor cannot grant more than their rating. */
static int apply_user_fields(wreq *q, const json_tok *t, store_user *u, int *pw_changed)
{
    char pw[256];
    int64_t rating;
    int rc;
    *pw_changed = 0;
    rc = get_str(t, "password", pw, sizeof pw);
    if (rc < 0) {
        fail(q, 400, TR(web_api_invalid_json));
        return -1;
    }
    if (rc == 0) {
        if (!password_ok(pw)) {
            fail(q, 400, TR(web_api_password_length));
            return -1;
        }
        if (auth_hash_password(slice_cstr(pw), u->password_hash) != 0) {
            fail(q, 500, TR(web_api_internal));
            return -1;
        }
        *pw_changed = 1;
    }
    if (get_str(t, "first_name", u->first_name, sizeof u->first_name) < 0 ||
        get_str(t, "last_name", u->last_name, sizeof u->last_name) < 0 ||
        get_str(t, "email", u->email, sizeof u->email) < 0) {
        fail(q, 400, TR(web_api_invalid_json));
        return -1;
    }
    rc = get_int(t, "network_rating", -1, 12, &rating);
    if (rc < 0) {
        fail(q, 400, TR(web_api_invalid_json));
        return -1;
    }
    if (rc == 0) {
        if (rating > q->v.u.network_rating) {
            fail(q, 403, TR(web_api_rating_too_high));
            return -1;
        }
        u->network_rating = (int)rating;
    }
    rc = get_int(t, "pilot_rating", 0, 255, &rating);
    if (rc == 0)
        u->pilot_rating = (int)rating;
    return 0;
}

static void user_update_work(wreq *q)
{
    json_tok t[MAX_TOKS];
    int64_t cid;
    int pw_changed, old_rating;
    if (!require(q, FSD_RATING_SUPERVISOR) || parse_body(q, t) != 0)
        return;
    if (get_int(t, "cid", 1, 2147483647, &cid) != 0) {
        fail(q, 400, TR(web_api_invalid_json));
        return;
    }
    if (store_user_get(q->w->dep.d, (int)cid, &q->user) != 0) {
        fail(q, 404, TR(web_api_not_found));
        return;
    }
    if (!viewer_can_manage(&q->v, &q->user)) {
        fail(q, 403, TR(web_api_update_refused));
        return;
    }
    old_rating = q->user.network_rating;
    if (apply_user_fields(q, t, &q->user, &pw_changed) != 0)
        return;
    if (pw_changed || q->user.network_rating < old_rating)
        q->user.token_epoch++; /* invalidates the user's JWTs */
    if (store_user_update(q->w->dep.d, &q->user) != 0) {
        fail(q, 500, TR(web_api_internal));
        return;
    }
    if (pw_changed || q->user.network_rating < old_rating) {
        auth_revoke_sessions(q->w->dep.a, q->user.cid, NULL, pw_changed);
        q->gone_cid = q->user.cid;
        q->gone_epoch = (unsigned)q->user.token_epoch;
        q->gone_why = V2SRV_ACCOUNT_CHANGED;
    }
    put_user(&q->out, &q->user, 0);
    q->status = 200;
}

static void user_create_work(wreq *q)
{
    json_tok t[MAX_TOKS];
    int pw_changed;
    int64_t rating;
    if (!require(q, FSD_RATING_SUPERVISOR) || parse_body(q, t) != 0)
        return;
    memset(&q->user, 0, sizeof q->user);
    if (get_int(t, "network_rating", -1, 12, &rating) != 0 || json_get(t, 0, "password") < 0 ||
        t[json_get(t, 0, "password")].kind != JSON_STRING) {
        fail(q, 400, TR(web_api_invalid_json));
        return;
    }
    if (apply_user_fields(q, t, &q->user, &pw_changed) != 0)
        return;
    if (store_user_create(q->w->dep.d, &q->user) != 0) {
        fail(q, 500, TR(web_api_internal));
        return;
    }
    put_user(&q->out, &q->user, 0);
    q->status = 201;
}

/* GET /api/v1/users?query=&page= */
static void users_list_work(wreq *q)
{
    char query[128] = "", page_s[16] = "";
    int i;
    if (!require(q, FSD_RATING_SUPERVISOR))
        return;
    http_form_get(http_query(q->r), "query", query, sizeof query);
    q->page = 1;
    if (http_form_get(http_query(q->r), "page", page_s, sizeof page_s) == 0)
        slice_to_int(slice_cstr(page_s), 1, 1000000, &q->page);
    if (store_user_list(q->w->dep.d, query, (q->page - 1) * LIST_PAGE, q->users, LIST_PAGE, &q->n, &q->total) != 0) {
        fail(q, 500, TR(web_api_internal));
        return;
    }
    buf_puts(&q->out, "{\"users\":[");
    for (i = 0; i < q->n; i++) {
        if (i)
            buf_putc(&q->out, ',');
        put_user(&q->out, &q->users[i], 1);
    }
    buf_puts(&q->out, "],\"total\":");
    buf_put_i64(&q->out, q->total);
    buf_puts(&q->out, ",\"page\":");
    buf_put_i64(&q->out, q->page);
    buf_puts(&q->out, ",\"page_size\":");
    buf_put_i64(&q->out, LIST_PAGE);
    buf_putc(&q->out, '}');
    q->status = 200;
}

/* DELETE /api/v1/user/{cid} */
static void user_delete_work(wreq *q)
{
    if (!require(q, FSD_RATING_SUPERVISOR))
        return;
    if (q->cid == q->v.u.cid) {
        fail(q, 400, TR(web_api_delete_yourself));
        return;
    }
    if (store_user_get(q->w->dep.d, q->cid, &q->user) != 0) {
        fail(q, 404, TR(web_api_not_found));
        return;
    }
    if (!viewer_can_manage(&q->v, &q->user)) {
        fail(q, 403, TR(web_api_delete_refused));
        return;
    }
    if (store_user_delete(q->w->dep.d, q->cid) != 0) {
        fail(q, 500, TR(web_api_internal));
        return;
    }
    q->gone_cid = q->cid;
    q->gone_epoch = (unsigned)q->user.token_epoch + 1u; /* it never had that one */
    q->gone_why = V2SRV_ACCOUNT_DELETED;
    q->status = 200;
}

/* ---- config ---- */

static void config_load_work(wreq *q)
{
    settings_data sd;
    static const char *const keys[] = {SETTINGS_KEY_WELCOME, SETTINGS_KEY_IDENT, SETTINGS_KEY_HOSTNAME,
                                       SETTINGS_KEY_LOCATION, SETTINGS_KEY_BASE_URL};
    size_t i;
    if (!require(q, FSD_RATING_ADMINISTRATOR))
        return;
    settings_get(q->w->dep.s, &sd);
    buf_puts(&q->out, "{\"key_value_pairs\":[");
    for (i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        if (i)
            buf_putc(&q->out, ',');
        buf_puts(&q->out, "{\"key\":");
        json_put_string(&q->out, keys[i]);
        buf_puts(&q->out, ",\"value\":");
        json_put_string(&q->out, settings_field(&sd, keys[i], NULL));
        buf_putc(&q->out, '}');
    }
    buf_puts(&q->out, "]}");
    q->status = 200;
}

static void config_update_work(wreq *q)
{
    json_tok t[MAX_TOKS];
    int arr, i;
    char key[64];
    if (!require(q, FSD_RATING_ADMINISTRATOR) || parse_body(q, t) != 0)
        return;
    arr = json_get(t, 0, "key_value_pairs");
    if (arr < 0 || t[arr].kind != JSON_ARRAY) {
        fail(q, 400, TR(web_api_invalid_json));
        return;
    }
    /* Validate every pair before changing anything. */
    for (i = 0; i < t[arr].size; i++) {
        int kv = json_at(t, arr, i), ki = json_get(t, kv, "key"), vi = json_get(t, kv, "value");
        if (ki < 0 || vi < 0 || json_string(&t[ki], key, sizeof key) != 0 ||
            json_string(&t[vi], q->str, sizeof q->str) != 0) {
            fail(q, 400, TR(web_api_invalid_json));
            return;
        }
        if (setting_allowed(key, q->str) != 0) {
            fail(q, 400, TR(web_api_setting_refused));
            return;
        }
    }
    for (i = 0; i < t[arr].size; i++) {
        int kv = json_at(t, arr, i), ki = json_get(t, kv, "key"), vi = json_get(t, kv, "value"), rc;
        json_string(&t[ki], key, sizeof key);
        json_string(&t[vi], q->str, sizeof q->str);
        rc = settings_set(q->w->dep.s, key, q->str);
        if (rc == -2) {
            fail(q, 400, TR(web_api_setting_too_long));
            return;
        }
        if (rc != 0) {
            fail(q, 500, TR(web_api_setting_not_stored));
            return;
        }
    }
    q->status = 200;
}

static void config_rotate_work(wreq *q)
{
    if (!require(q, FSD_RATING_ADMINISTRATOR))
        return;
    if (settings_rotate_secret(q->w->dep.s) != 0) {
        fail(q, 500, TR(web_api_internal));
        return;
    }
    store_session_purge(q->w->dep.d, 1LL << 62); /* sign everyone out of the web too */
    q->status = 200;
}

/* ---- X-Plane's airports for the sweatbox (app/airports.h) ---- */

static void put_airports(buf *b, const airports_info *i)
{
    static const char *const states[] = {"off", "coming", "ready", "failed"};
    static const char *const modes[] = {"ask", AIRPORTS_ACCEPT, "off"};
    char why[256];
    airports_why(i, TEXT_ENGLISH, why, sizeof why);
    buf_puts(b, "{\"state\":\"");
    buf_puts(b, states[i->state]);
    buf_puts(b, "\",\"percent\":");
    buf_put_i64(b, i->percent);
    buf_puts(b, ",\"problem\":");
    if (why[0] != '\0')
        json_put_string(b, why);
    else
        buf_puts(b, "null");
    buf_puts(b, ",\"setting\":\"");
    buf_puts(b, modes[i->mode]);
    buf_puts(b, i->own_file ? "\",\"own_file\":true,\"title\":" : "\",\"own_file\":false,\"title\":");
    json_put_string(b, i->title);
    buf_puts(b, ",\"date\":");
    json_put_string(b, i->date);
    buf_puts(b, ",\"size\":");
    buf_put_u64(b, i->size);
    buf_puts(b, ",\"airports\":");
    buf_put_u64(b, i->airports);
    buf_puts(b, i->newer ? ",\"newer\":true,\"source\":" : ",\"newer\":false,\"source\":");
    json_put_string(b, i->host);
    buf_puts(b, ",\"licence\":{\"id\":\"" AIRPORTS_LICENCE "\",\"accepted\":");
    buf_puts(b, i->by_setting || (i->mode == AIRPORTS_ASK && i->record.accepted) ? "true" : "false");
    buf_puts(b, i->by_setting ? ",\"by_setting\":true,\"cid\":" : ",\"by_setting\":false,\"cid\":");
    if (i->record.cid > 0)
        buf_put_i64(b, i->record.cid);
    else
        buf_puts(b, "null");
    buf_puts(b, ",\"at\":");
    if (i->record.at > 0) {
        buf_putc(b, '"');
        put_rfc3339(b, i->record.at);
        buf_putc(b, '"');
    } else
        buf_puts(b, "null");
    buf_puts(b, "}}");
}

/* GET: only who asks is checked here; the rest is on the loop. */
static void airports_work(wreq *q)
{
    json_tok t[MAX_TOKS];
    char licence[16];
    airports_record r;
    airports *a = q->w->dep.airports;
    int accept = slice_eq_cstr(http_method(q->r), "POST");
    if (!require(q, FSD_RATING_ADMINISTRATOR))
        return;
    if (a == NULL) {
        fail(q, 404, TR(web_api_no_airports));
        return;
    }
    q->status = 200;
    if (slice_eq_cstr(http_method(q->r), "GET"))
        return;
    if (accept && parse_body(q, t) != 0)
        return;
    if (accept && (get_str(t, "licence", licence, sizeof licence) != 0 || strcmp(licence, AIRPORTS_LICENCE) != 0)) {
        fail(q, 400, TR(web_api_airports_licence));
        return;
    }
    if (airports_setting(a) != AIRPORTS_ASK || (!accept && airports_own_file(a))) {
        fail(q, 409, TR(web_api_airports_fixed));
        return;
    }
    if (airports_record_write(q->w->dep.d, accept, q->v.u.cid, now_unix(), &r) != 0) {
        if (!fail_store(q))
            fail(q, 500, TR(web_api_setting_not_stored));
        return;
    }
    if ((q->extra = malloc(sizeof r)) != NULL)
        memcpy(q->extra, &r, sizeof r);
}

static void airports_api_finish(wreq *q)
{
    airports *a = q->w->dep.airports;
    if (q->status == 200) {
        const airports_record *r = q->extra;
        airports_info i;
        if (r != NULL) {
            airports_set_record(a, r);
            if (r->accepted)
                airports_again(a);
        }
        airports_get(a, &i);
        put_airports(&q->out, &i);
    }
    api_finish(q);
}

/* Parse "YYYY-MM-DDTHH:MM:SS[.fff]Z" to unix seconds. */
static int parse_rfc3339(const char *s, long long *out)
{
    int y, mo, d, h, mi, se;
    long long days;
    if (strlen(s) < 20)
        return -1;
    if (slice_to_int(slice_make(s, 4), 1970, 9999, &y) != 0 || s[4] != '-' ||
        slice_to_int(slice_make(s + 5, 2), 1, 12, &mo) != 0 || s[7] != '-' ||
        slice_to_int(slice_make(s + 8, 2), 1, 31, &d) != 0 || (s[10] != 'T' && s[10] != ' ') ||
        slice_to_int(slice_make(s + 11, 2), 0, 23, &h) != 0 || s[13] != ':' ||
        slice_to_int(slice_make(s + 14, 2), 0, 59, &mi) != 0 || s[16] != ':' ||
        slice_to_int(slice_make(s + 17, 2), 0, 60, &se) != 0)
        return -1;
    /* days from civil (Howard Hinnant) */
    {
        int yy = y - (mo <= 2);
        int era = yy / 400;
        int yoe = yy - era * 400;
        int doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
        int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
        days = (long long)era * 146097 + doe - 719468;
    }
    *out = days * 86400 + h * 3600 + mi * 60 + se;
    return 0;
}

/* main's createtoken: now returns a revocable API token. */
static void config_createtoken_work(wreq *q)
{
    json_tok t[MAX_TOKS];
    char when[64], tok[64];
    long long exp;
    if (!require(q, FSD_RATING_ADMINISTRATOR) || parse_body(q, t) != 0)
        return;
    if (get_str(t, "expiry_date_time", when, sizeof when) != 0 || parse_rfc3339(when, &exp) != 0) {
        fail(q, 400, TR(web_api_invalid_json));
        return;
    }
    if (exp <= now_unix()) {
        fail(q, 400, TR(web_api_expiry_past));
        return;
    }
    if (auth_api_token_create_for(q->w->dep.a, &q->v.u, "api (config/createtoken)", exp, tok, &q->id) != 0) {
        fail(q, 500, TR(web_api_internal));
        return;
    }
    buf_puts(&q->out, "{\"token\":");
    json_put_string(&q->out, tok);
    buf_putc(&q->out, '}');
    q->status = 200;
}

/* ---- API tokens (own) ---- */

/* GET, PUT /api/v1/account/language: the language that one's own account
 * reads openfsd in, and those there are. */
static void language_work(wreq *q)
{
    char tag[STORE_LANGUAGE_MAX] = "";
    int i;
    if (!require(q, FSD_RATING_OBSERVER))
        return;
    if (slice_eq_cstr(http_method(q->r), "PUT")) {
        json_tok t[MAX_TOKS];
        text_lang l = -1;
        int rc;
        if (parse_body(q, t) != 0)
            return;
        if (get_str(t, "language", tag, sizeof tag) != 0 || (tag[0] != '\0' && (l = text_lang_find(tag)) < 0)) {
            fail(q, 400, TR(web_api_language_unknown));
            return;
        }
        if (l >= 0)
            language_tag(l, tag);
        rc = store_language_set(q->w->dep.d, q->v.u.cid, tag);
        if (rc != 0) {
            fail(q, rc == STORE_TOO_OLD ? 409 : 500,
                 rc == STORE_TOO_OLD ? TR(web_api_language_too_old) : TR(web_api_internal));
            return;
        }
        memcpy(q->str2, tag, sizeof tag);
        q->new_language = q->v.u.cid;
    } else if (store_language_get(q->w->dep.d, q->v.u.cid, tag, sizeof tag) != 0) {
        fail(q, 500, TR(web_api_internal));
        return;
    }
    buf_puts(&q->out, "{\"language\":");
    json_put_string(&q->out, tag);
    buf_puts(&q->out, ",\"available\":[");
    for (i = 0; i < TEXT_LANGS; i++) {
        buf_puts(&q->out, i ? ",{\"tag\":" : "{\"tag\":");
        json_put_string(&q->out, text_langs[i].tag);
        buf_puts(&q->out, ",\"name\":");
        json_put_string(&q->out, text_langs[i].name);
        buf_putc(&q->out, '}');
    }
    buf_puts(&q->out, "]}");
    q->status = 200;
}

static void tokens_list_work(wreq *q)
{
    int i;
    if (!require(q, FSD_RATING_OBSERVER))
        return;
    if (store_token_list(q->w->dep.d, q->v.u.cid, q->toks, MAX_TOKENS, &q->n) != 0) {
        fail(q, 500, TR(web_api_internal));
        return;
    }
    buf_puts(&q->out, "{\"tokens\":[");
    for (i = 0; i < q->n; i++) {
        store_token *k = &q->toks[i];
        if (i)
            buf_putc(&q->out, ',');
        buf_puts(&q->out, "{\"id\":");
        buf_put_i64(&q->out, k->id);
        buf_puts(&q->out, ",\"name\":");
        json_put_string(&q->out, k->name);
        buf_puts(&q->out, ",\"created_at\":\"");
        put_rfc3339(&q->out, k->created_at);
        buf_puts(&q->out, "\",\"expires_at\":");
        if (k->expires_at) {
            buf_putc(&q->out, '"');
            put_rfc3339(&q->out, k->expires_at);
            buf_putc(&q->out, '"');
        } else {
            buf_puts(&q->out, "null");
        }
        buf_puts(&q->out, ",\"last_used_at\":");
        if (k->last_used_at) {
            buf_putc(&q->out, '"');
            put_rfc3339(&q->out, k->last_used_at);
            buf_putc(&q->out, '"');
        } else {
            buf_puts(&q->out, "null");
        }
        buf_putc(&q->out, '}');
    }
    buf_puts(&q->out, "]}");
    q->status = 200;
}

static void tokens_create_work(wreq *q)
{
    json_tok t[MAX_TOKS];
    char name[STORE_NAME_MAX], tok[64];
    int64_t days = 0;
    if (!require(q, FSD_RATING_OBSERVER) || parse_body(q, t) != 0)
        return;
    if (get_str(t, "name", name, sizeof name) != 0 || name[0] == '\0' ||
        get_int(t, "expires_in_days", 1, 3650, &days) < 0) {
        fail(q, 400, TR(web_api_token_fields));
        return;
    }
    {
        int n = 0;
        if (store_token_count(q->w->dep.d, q->v.u.cid, &n) != 0 || n >= MAX_TOKENS_PER_USER) {
            fail(q, 409, TR(web_api_token_limit));
            return;
        }
    }
    if (auth_api_token_create_for(q->w->dep.a, &q->v.u, name, days ? now_unix() + days * 86400 : 0, tok, &q->id) !=
        0) {
        fail(q, 500, TR(web_api_internal));
        return;
    }
    buf_puts(&q->out, "{\"id\":");
    buf_put_i64(&q->out, q->id);
    buf_puts(&q->out, ",\"token\":");
    json_put_string(&q->out, tok);
    buf_putc(&q->out, '}');
    q->status = 201;
}

static void tokens_delete_work(wreq *q)
{
    if (!require(q, FSD_RATING_OBSERVER))
        return;
    if (store_token_delete(q->w->dep.d, q->cid, q->v.u.cid) != 0) {
        fail(q, 404, TR(web_api_not_found));
        return;
    }
    q->status = 200;
}

/* ---- flight plans (own, by callsign) ---- */

static int plans_enabled(wreq *q)
{
    if (q->w->dep.fp_relink_s <= 0) {
        fail(q, 404, TR(web_api_plans_kept_by_core));
        return 0;
    }
    return 1;
}

static void put_plan(wreq *q, const store_flightplan *fp)
{
    buf *b = &q->out;
    char text[2 * STORE_PLAN_MAX + WEB_PLAN_FIELDS];
    const char *f[WEB_PLAN_FIELDS];
    int i, ok = web_plan_fields(fp->callsign, fp->plan, text, sizeof text, f) == 0;
    buf_puts(b, "{\"callsign\":");
    json_put_string(b, fp->callsign);
    for (i = 0; i < WEB_PLAN_FIELDS; i++) {
        buf_puts(b, ",\"");
        buf_puts(b, web_plan_names[i]);
        buf_puts(b, "\":");
        json_put_string(b, ok ? f[i] : "");
    }
    buf_puts(b, ",\"revision\":");
    buf_put_i64(b, fp->revision);
    buf_puts(b, ",\"filed_at\":\"");
    put_rfc3339(b, fp->filed_at);
    buf_puts(b, "\",\"updated_at\":\"");
    put_rfc3339(b, fp->updated_at);
    buf_puts(b, "\",\"relink_until\":\"");
    put_rfc3339(b, fp->active_at + q->w->dep.fp_relink_s);
    buf_puts(b, "\"}");
}

static void plans_list_work(wreq *q)
{
    int i;
    if (!require(q, FSD_RATING_OBSERVER) || !plans_enabled(q))
        return;
    if (web_plans_load(q) != 0) {
        fail(q, 500, TR(web_api_internal));
        return;
    }
    buf_puts(&q->out, "{\"flightplans\":[");
    for (i = 0; i < q->n; i++) {
        if (i)
            buf_putc(&q->out, ',');
        put_plan(q, &q->fps[i]);
    }
    buf_puts(&q->out, "]}");
    q->status = 200;
}

static void plan_get_work(wreq *q)
{
    if (!require(q, FSD_RATING_OBSERVER) || !plans_enabled(q))
        return;
    if (store_fp_find(q->w->dep.d, q->v.u.cid, q->str2, now_unix() - q->w->dep.fp_relink_s, &q->fps[0]) != 0) {
        fail(q, 404, TR(web_api_not_found));
        return;
    }
    put_plan(q, &q->fps[0]);
    q->status = 200;
}

static void plan_post_work(wreq *q)
{
    json_tok t[MAX_TOKS];
    char vals[WEB_PLAN_FIELDS][STORE_PLAN_MAX];
    const char *f[WEB_PLAN_FIELDS];
    text_ref why = NULL;
    store_flightplan fp;
    int i, have = 0, rc;
    if (!require(q, FSD_RATING_OBSERVER) || !plans_enabled(q) || parse_body(q, t) != 0)
        return;
    memset(&fp, 0, sizeof fp);
    if (get_str(t, "callsign", fp.callsign, sizeof fp.callsign) != 0) {
        fail(q, 400, TR(web_plans_refused_callsign));
        return;
    }
    for (i = 0; fp.callsign[i]; i++)
        if (fp.callsign[i] >= 'a' && fp.callsign[i] <= 'z')
            fp.callsign[i] = (char)(fp.callsign[i] - 'a' + 'A');
    for (i = 0; i < WEB_PLAN_FIELDS; i++) {
        rc = get_str(t, web_plan_names[i], vals[i], sizeof vals[i]);
        if (rc < 0) {
            fail(q, 400, TR(web_api_plan_field));
            return;
        }
        if (rc > 0)
            vals[i][0] = '\0';
        f[i] = vals[i];
    }
    if (web_plan_compose(fp.callsign, f, fp.plan, sizeof fp.plan, &why) != 0) {
        fail(q, 400, why);
        return;
    }
    if (web_plans_load(q) != 0) {
        fail(q, 500, TR(web_api_internal));
        return;
    }
    for (i = 0; i < q->n; i++)
        have |= strcmp(q->fps[i].callsign, fp.callsign) == 0;
    if (!have && q->n >= WEB_PLANS_PER_ACCOUNT) {
        fail(q, 409, TR(web_api_plan_limit));
        return;
    }
    fp.cid = q->v.u.cid;
    if (store_fp_put(q->w->dep.d, &fp, now_unix()) != 0 || store_fp_get(q->w->dep.d, fp.cid, fp.callsign, &fp) != 0) {
        fail(q, 500, TR(web_api_internal));
        return;
    }
    put_plan(q, &fp);
    q->status = have ? 200 : 201;
}

static void plan_delete_work(wreq *q)
{
    if (!require(q, FSD_RATING_OBSERVER) || !plans_enabled(q))
        return;
    if (store_fp_delete(q->w->dep.d, q->v.u.cid, q->str2) != 0) {
        fail(q, 404, TR(web_api_not_found));
        return;
    }
    q->status = 200;
}

/* /api/v1/flightplans/{callsign}: the callsign into q->str2. */
static int plan_path(slice p, char *out, size_t cap)
{
    static const char prefix[] = "/api/v1/flightplans/";
    size_t i;
    if (!slice_has_prefix(p, prefix))
        return -1;
    p = slice_drop(p, sizeof prefix - 1u);
    if (p.n == 0 || p.n >= cap || p.n >= STORE_CALLSIGN_MAX)
        return -1;
    for (i = 0; i < p.n; i++) {
        char c = p.p[i];
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        out[i] = c;
    }
    out[p.n] = '\0';
    return v2_label_valid(slice_make(out, p.n)) ? 0 : -1;
}

static int start_plan(web *w, http_req *r, wreq_fn work, const char *cs)
{
    wreq *q = wreq_new(w, r, work, api_finish);
    if (q) {
        memcpy(q->str2, cs, strlen(cs) + 1);
        wreq_submit(q);
    }
    return 1;
}

/* ---- FSD connection control (loop side does the work) ---- */

static void fsdconn_work(wreq *q)
{
    char field[64];
    if (!require(q, FSD_RATING_SUPERVISOR))
        return;
    /* str2 = the target (callsign or "#" session id), str = text/reason */
    if (target_read(q->r, field, sizeof field) == 0)
        memcpy(q->str2, field, strlen(field) + 1);
    if (form_or_json(q->r, "reason", q->str, sizeof q->str) != 0 &&
        form_or_json(q->r, "text", q->str, sizeof q->str) != 0)
        q->str[0] = '\0';
    q->status = 200;
}

static void kick_finish(wreq *q)
{
    fsd_online o;
    if (q->status == 200) {
        if (q->str2[0] == '\0') {
            fail(q, 400, TR(web_api_invalid_json));
        } else if (target_find(q->w, q->str2, &o) == 0 && !viewer_can_kick(&q->v, o.cid, o.max_rating)) {
            fail(q, 403, TR(web_api_kick_refused));
        } else if (target_kick(q->w, q->str2, q->str) != 0) {
            fail(q, 404, TR(web_api_callsign_not_found));
        }
        q->str2[0] = '\0';
    }
    api_finish(q);
}

static void message_finish(wreq *q)
{
    if (q->status == 200) {
        if (q->str2[0] == '\0' || q->str[0] == '\0')
            fail(q, 400, TR(web_api_need_callsign_and_text));
        else if (target_message(q->w, q->str2, q->str) != 0)
            fail(q, 404, TR(web_api_callsign_not_found));
        q->str2[0] = '\0';
    }
    api_finish(q);
}

static void broadcast_finish(wreq *q)
{
    if (q->status == 200) {
        if (q->str[0] == '\0')
            fail(q, 400, TR(web_api_need_text));
        else
            fsd_broadcast(q->w->dep.fsd, q->str);
        q->str2[0] = '\0';
    }
    api_finish(q);
}

/* ---- routing ---- */

static int start(web *w, http_req *r, wreq_fn work, wreq_fn finish, int cid)
{
    wreq *q = wreq_new(w, r, work, finish);
    if (q) {
        q->cid = cid;
        wreq_submit(q);
    }
    return 1;
}

int api_route(web *w, http_req *r)
{
    slice m = http_method(r), p = http_path(r);
    int post = slice_eq_cstr(m, "POST"), get = slice_eq_cstr(m, "GET"), id = 0;

    if (!slice_has_prefix(p, "/api/v1/") && !slice_eq_cstr(p, "/j"))
        return 0;
    if (post && (slice_eq_cstr(p, "/api/v1/fsd-jwt") || slice_eq_cstr(p, "/j"))) {
        start_password_job(w, r, fsdjwt_cid(r), fsdjwt_work, fsdjwt_finish, fsdjwt_too_many);
        return 1;
    }
    if (post && slice_eq_cstr(p, "/api/v1/auth/login")) {
        start_password_job(w, r, login_cid(r), login_work, api_finish, login_too_many);
        return 1;
    }
    if (post && slice_eq_cstr(p, "/api/v1/auth/refresh"))
        return start(w, r, refresh_work, api_finish, 0);
    if (post && slice_eq_cstr(p, "/api/v1/user/load"))
        return start(w, r, user_load_work, api_finish, 0);
    if (slice_eq_cstr(m, "PATCH") && slice_eq_cstr(p, "/api/v1/user/update"))
        return start(w, r, user_update_work, api_finish, 0);
    if (post && slice_eq_cstr(p, "/api/v1/user/create"))
        return start(w, r, user_create_work, api_finish, 0);
    if (get && slice_eq_cstr(p, "/api/v1/users"))
        return start(w, r, users_list_work, api_finish, 0);
    if (slice_eq_cstr(m, "DELETE") && path_param_int(p, "/api/v1/user/", &id) == 0)
        return start(w, r, user_delete_work, api_finish, id);
    if (get && slice_eq_cstr(p, "/api/v1/config/load"))
        return start(w, r, config_load_work, api_finish, 0);
    if (post && slice_eq_cstr(p, "/api/v1/config/update"))
        return start(w, r, config_update_work, api_finish, 0);
    if (post && slice_eq_cstr(p, "/api/v1/config/resetsecretkey"))
        return start(w, r, config_rotate_work, api_finish, 0);
    if ((get || slice_eq_cstr(m, "DELETE")) && slice_eq_cstr(p, "/api/v1/airports"))
        return start(w, r, airports_work, airports_api_finish, 0);
    if (post && slice_eq_cstr(p, "/api/v1/airports/accept"))
        return start(w, r, airports_work, airports_api_finish, 0);
    if (post && slice_eq_cstr(p, "/api/v1/config/createtoken"))
        return start(w, r, config_createtoken_work, api_finish, 0);
    if ((get || slice_eq_cstr(m, "PUT")) && slice_eq_cstr(p, "/api/v1/account/language"))
        return start(w, r, language_work, api_finish, 0);
    if (get && slice_eq_cstr(p, "/api/v1/tokens"))
        return start(w, r, tokens_list_work, api_finish, 0);
    if (post && slice_eq_cstr(p, "/api/v1/tokens"))
        return start(w, r, tokens_create_work, api_finish, 0);
    if (slice_eq_cstr(m, "DELETE") && path_param_int(p, "/api/v1/tokens/", &id) == 0)
        return start(w, r, tokens_delete_work, api_finish, id);
    if (get && slice_eq_cstr(p, "/api/v1/flightplans"))
        return start(w, r, plans_list_work, api_finish, 0);
    if (post && slice_eq_cstr(p, "/api/v1/flightplans"))
        return start(w, r, plan_post_work, api_finish, 0);
    if (slice_has_prefix(p, "/api/v1/flightplans/")) {
        char cs[STORE_CALLSIGN_MAX];
        if (plan_path(p, cs, sizeof cs) != 0) {
            respond_api_error(r, 404, TL(request_lang(r, NULL), web_api_not_found));
            return 1;
        }
        if (get)
            return start_plan(w, r, plan_get_work, cs);
        if (slice_eq_cstr(m, "DELETE"))
            return start_plan(w, r, plan_delete_work, cs);
    }
    if (post && slice_eq_cstr(p, "/api/v1/fsdconn/kickuser"))
        return start(w, r, fsdconn_work, kick_finish, 0);
    if (post && slice_eq_cstr(p, "/api/v1/fsdconn/message"))
        return start(w, r, fsdconn_work, message_finish, 0);
    if (post && slice_eq_cstr(p, "/api/v1/fsdconn/broadcast"))
        return start(w, r, fsdconn_work, broadcast_finish, 0);
    if (slice_has_prefix(p, "/api/v1/data/") || slice_eq_cstr(p, "/api/v1/online") || slice_eq_cstr(p, "/api/v1/live"))
        return 0; /* data_route handles GET; other methods fall through to 404 */
    respond_api_error(r, 404, TL(request_lang(r, NULL), web_api_not_found));
    return 1;
}

/* Web layer core: dispatch, viewer resolution, async request plumbing. */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/json.h"
#include "core/log.h"
#include "crypto/crypto.h"
#include "web/internal.h"

long long now_unix(void) { return (long long)time(NULL); }

web *web_new(const web_deps *deps)
{
    web *w = calloc(1, sizeof *w);
    if (w == NULL)
        return NULL;
    w->dep = *deps;
    buf_init(&w->feed, 64u * 1024 * 1024);
    w->dirty = calloc(LIVE_MAX_DIRTY, sizeof *w->dirty);
    w->gone = calloc(LIVE_MAX_DIRTY, sizeof *w->gone);
    if (w->dirty == NULL || w->gone == NULL || fsd_subscribe(deps->fsd, live_on_event, w) != 0) {
        web_free(w);
        return NULL;
    }
    return w;
}

void web_free(web *w)
{
    if (w == NULL)
        return;
    live_free(w);
    buf_free(&w->feed);
    free(w->dirty);
    free(w->gone);
    free(w);
}

void web_tick(web *w) { live_tick(w); }

void web_handle(void *ctx, http_req *r)
{
    web *w = ctx;
    if (assets_route(r) || data_route(w, r) || api_route(w, r) || pages_route(w, r))
        return;
    respond_text(r, 404, "not found\n");
}

/* ---- responses ---- */

void respond_text(http_req *r, int status, const char *text)
{
    http_respond(r, status, "text/plain; charset=utf-8", NULL, text, strlen(text));
}

void respond_json(http_req *r, int status, const buf *b)
{
    http_respond_buf(r, status, "application/json", "Cache-Control: no-store\r\n", b);
}

void respond_api_ok(http_req *r, int status, const buf *data)
{
    buf b;
    buf_init(&b, 16u * 1024 * 1024);
    buf_puts(&b, "{\"version\":\"v1\",\"err\":null,\"data\":");
    if (data)
        buf_put(&b, data->p, data->len);
    else
        buf_puts(&b, "null");
    buf_putc(&b, '}');
    respond_json(r, status, &b);
    buf_free(&b);
}

void respond_api_error(http_req *r, int status, const char *msg)
{
    buf b;
    buf_init(&b, 4096);
    buf_puts(&b, "{\"version\":\"v1\",\"err\":");
    json_put_string(&b, msg);
    buf_puts(&b, ",\"data\":null}");
    respond_json(r, status, &b);
    buf_free(&b);
}

void respond_redirect(http_req *r, const char *location, const char *extra_headers)
{
    buf h;
    buf_init(&h, 4096);
    buf_puts(&h, "Location: ");
    buf_puts(&h, location);
    buf_puts(&h, "\r\n");
    if (extra_headers)
        buf_puts(&h, extra_headers);
    buf_putc(&h, '\0');
    http_respond(r, 303, NULL, h.err ? NULL : h.p, NULL, 0);
    buf_free(&h);
}

void put_rfc3339(buf *b, long long t)
{
    time_t tt = (time_t)t;
    struct tm tm;
    char s[32];
#ifdef _WIN32
    gmtime_s(&tm, &tt);
#else
    gmtime_r(&tt, &tm);
#endif
    strftime(s, sizeof s, "%Y-%m-%dT%H:%M:%SZ", &tm);
    buf_puts(b, s);
}

int path_param_int(slice path, const char *prefix, int *out)
{
    size_t n = strlen(prefix), end;
    if (!slice_has_prefix(path, prefix))
        return -1;
    path = slice_drop(path, n);
    for (end = 0; end < path.n && path.p[end] != '/'; end++)
        ;
    return slice_to_int(slice_make(path.p, end), 1, 2147483647, out);
}

int body_is_json(const http_req *r)
{
    return slice_has_prefix(http_header(r, "Content-Type"), "application/json");
}

/* A string field from a JSON object body or a form body. */
int form_or_json(const http_req *r, const char *key, char *out, size_t cap)
{
    if (body_is_json(r)) {
        json_tok t[128];
        int i;
        if (json_parse(http_body(r), t, 128) < 0)
            return -1;
        i = json_get(t, 0, key);
        if (i < 0)
            return -1;
        if (t[i].kind == JSON_STRING)
            return json_string(&t[i], out, cap);
        if (t[i].kind == JSON_NUMBER && t[i].raw.n < cap) {
            memcpy(out, t[i].raw.p, t[i].raw.n);
            out[t[i].raw.n] = '\0';
            return 0;
        }
        return -1;
    }
    return http_form_get(http_body(r), key, out, cap);
}

int viewer_at_least(const viewer *v, int rating) { return v->authed && v->u.network_rating >= rating; }

int viewer_can_manage(const viewer *v, const db_user *t)
{
    if (!v->authed)
        return 0;
    return t->cid == v->u.cid || v->u.network_rating >= FSD_RATING_ADMINISTRATOR ||
           t->network_rating < v->u.network_rating;
}

void client_ip(const web *w, const http_req *r, char out[64])
{
    const char *peer = http_peer_ip(r);
    size_t n = strlen(peer);
    if (w->dep.trusted_proxy && strcmp(peer, w->dep.trusted_proxy) == 0) {
        slice x = http_header(r, "X-Forwarded-For");
        if (x.n) {
            /* The last hop is the one the proxy itself saw. */
            size_t i = x.n;
            while (i > 0 && x.p[i - 1] != ',')
                i--;
            while (i < x.n && x.p[i] == ' ')
                i++;
            if (x.n - i > 0 && x.n - i < 64) {
                memcpy(out, x.p + i, x.n - i);
                out[x.n - i] = '\0';
                return;
            }
        }
    }
    if (n > 63)
        n = 63;
    memcpy(out, peer, n);
    out[n] = '\0';
}

int rate_allow(web *w, const http_req *r)
{
    char ip[64];
    long long now = loop_now_ms();
    int i, slot = -1, oldest = 0;
    client_ip(w, r, ip);
    for (i = 0; i < RATE_SLOTS; i++) {
        if (strcmp(w->rate[i].ip, ip) == 0) {
            slot = i;
            break;
        }
        if (w->rate[i].last_ms < w->rate[oldest].last_ms)
            oldest = i;
    }
    if (slot < 0) {
        slot = oldest; /* evict the least recently seen address */
        memcpy(w->rate[slot].ip, ip, sizeof ip);
        w->rate[slot].tokens = RATE_BURST;
    } else {
        w->rate[slot].tokens += (double)(now - w->rate[slot].last_ms) / 1000.0 * RATE_PER_SEC;
        if (w->rate[slot].tokens > RATE_BURST)
            w->rate[slot].tokens = RATE_BURST;
    }
    w->rate[slot].last_ms = now;
    if (w->rate[slot].tokens < 1.0)
        return 0;
    w->rate[slot].tokens -= 1.0;
    return 1;
}

int start_password_job(web *w, http_req *r, wreq_fn work, wreq_fn finish, const char *json_429)
{
    wreq *q;
    if (!rate_allow(w, r)) {
        if (json_429)
            http_respond(r, 429, "application/json", "Retry-After: 60\r\n", json_429, strlen(json_429));
        else
            http_respond(r, 429, "text/plain; charset=utf-8", "Retry-After: 60\r\n",
                         "Too many sign-in attempts. Wait a minute and try again.\n", 56);
        return 0;
    }
    if (w->pw_inflight >= MAX_PASSWORD_JOBS) {
        respond_text(r, 503, "Server busy. Try again shortly.\n");
        return 0;
    }
    q = wreq_new(w, r, work, finish);
    if (q == NULL)
        return 0;
    q->pw_job = 1;
    w->pw_inflight++;
    wreq_submit(q);
    return 1;
}

/* ---- async requests ---- */

static void resolve_viewer(wreq *q)
{
    viewer *v = &q->v;
    long long now = now_unix();
    if (q->bearer[0]) {
        slice tok = slice_cstr(q->bearer);
        if (slice_has_prefix(tok, AUTH_API_TOKEN_PREFIX)) {
            v->authed = auth_api_token_check(q->w->dep.a, tok, &v->u) == 0;
        } else {
            char key[129];
            auth_claims c;
            settings_jwt_secret(q->w->dep.s, key);
            if (auth_jwt_verify(key, tok, now, &c) == 0 && strcmp(c.token_type, "access") == 0 &&
                db_user_get(q->w->dep.d, c.cid, &v->u) == 0 && v->u.token_epoch == c.epoch) {
                /* The account's current rating wins over the token's. */
                if (c.network_rating < v->u.network_rating)
                    v->u.network_rating = c.network_rating;
                v->authed = 1;
            }
        }
    } else if (q->cookie_sid[0]) {
        unsigned char raw[40], csrf[32];
        long long exp;
        int cid;
        size_t n = base64_decode(slice_cstr(q->cookie_sid), raw, sizeof raw);
        if (n == 32) {
            sha256(raw, 32, v->sid_hash);
            if (db_session_get(q->w->dep.d, v->sid_hash, &cid, csrf, &exp) == 0 && exp > now &&
                db_user_get(q->w->dep.d, cid, &v->u) == 0) {
                v->authed = 1;
                v->via_session = 1;
                hex_encode(csrf, 32, v->csrf);
                v->csrf[64] = '\0';
            }
        }
    }
    if (v->authed && v->u.network_rating < FSD_RATING_OBSERVER)
        v->authed = 0; /* suspended or inactive accounts cannot use the web either */
    /* CSRF: form posts made with a cookie session must carry its token. */
    if (v->via_session && slice_eq_cstr(http_method(q->r), "POST")) {
        char got[80];
        if (http_form_get(http_body(q->r), "csrf", got, sizeof got) != 0 || strlen(got) != 64 ||
            !crypto_equal(got, v->csrf, 64)) {
            v->authed = 0;
            memcpy(q->msg, "Your session form expired. Please try again.", 45);
        }
    }
}

static void job_run(job *j)
{
    wreq *q = (wreq *)j;
    resolve_viewer(q);
    if (q->work)
        q->work(q);
}

static void job_done(job *j)
{
    wreq *q = (wreq *)j;
    q->finish(q);
}

wreq *wreq_new(web *w, http_req *r, wreq_fn work, wreq_fn finish)
{
    wreq *q = calloc(1, sizeof *q);
    slice auth_h;
    if (q == NULL) {
        respond_text(r, 503, "out of memory\n");
        return NULL;
    }
    q->j.run = job_run;
    q->j.done = job_done;
    q->w = w;
    q->r = r;
    q->work = work;
    q->finish = finish;
    buf_init(&q->out, 32u * 1024 * 1024);
    auth_h = http_header(r, "Authorization");
    if (slice_has_prefix(auth_h, "Bearer ") && auth_h.n - 7 < sizeof q->bearer) {
        memcpy(q->bearer, auth_h.p + 7, auth_h.n - 7);
        q->bearer[auth_h.n - 7] = '\0';
    } else if (http_cookie_get(r, SESSION_COOKIE, q->cookie_sid, sizeof q->cookie_sid) != 0) {
        q->cookie_sid[0] = '\0';
    }
    return q;
}

void wreq_submit(wreq *q) { workers_submit(q->w->dep.w, &q->j); }

void wreq_free(wreq *q)
{
    if (q->pw_job)
        q->w->pw_inflight--;
    buf_free(&q->out);
    free(q);
}

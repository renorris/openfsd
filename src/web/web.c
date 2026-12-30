/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Web layer core: dispatch, viewer resolution, async request plumbing. */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/json.h"
#include "core/log.h"
#include "crypto/crypto.h"
#include "net/clock.h"
#include "text/web.h"
#include "web/internal.h"

long long now_unix(void) { return clock_unix_s(); }

web *web_new(const web_deps *deps)
{
    web *w = calloc(1, sizeof *w);
    uint64_t seed = 0;
    if (w == NULL)
        return NULL;
    w->dep = *deps;
    w->started_unix = now_unix();
    (void)crypto_random(&seed, sizeof seed);
    web_limits_init(w, seed);
    w->max_subs = LIVE_MAX_SUBS;
    w->dirty = calloc(LIVE_MAX_DIRTY, sizeof *w->dirty);
    w->gone = calloc(LIVE_MAX_DIRTY, sizeof *w->gone);
    w->pw_gate = jobgate_new(deps->w, MAX_PASSWORD_JOBS, MAX_PASSWORD_WAITING);
    w->guard = deps->guard;
    if (w->guard == NULL)
        w->guard = w->own_guard = pwg_new_random();
    pwg_set_lane(w->guard, PWG_LANE_WEB, PASSWORD_BURST, PASSWORD_PER_MINUTE);
    pwg_set_waiting(w->guard, PWG_LANE_WEB, MAX_PASSWORD_WAITING);
    if (w->dirty == NULL || w->gone == NULL || w->pw_gate == NULL || w->guard == NULL || fsd_subscribe(deps->fsd, live_on_event, w) != 0) {
        web_free(w);
        return NULL;
    }
    return w;
}

void web_stop(web *w)
{
    if (w != NULL)
        jobgate_stop(w->pw_gate);
}

void web_free(web *w)
{
    if (w == NULL)
        return;
    fsd_unsubscribe(w->dep.fsd, live_on_event, w); /* people may still be online */
    live_free(w);
    pwg_cancel(w->guard, w);
    jobgate_free(w->pw_gate);
    pwg_free(w->own_guard);
    web_limits_free(w);
    pages_free(w);
    http_shared_free(w->feed);
    http_shared_free(w->snap);
    buf_free(&w->ops_stats);
    free(w->dirty);
    free(w->gone);
    free(w);
}

/* Expired web sessions were purged only at sign-in; do it hourly too. */
typedef struct {
    job j; /* must stay first */
    web *w;
} purge_job;

static void purge_run(job *j)
{
    purge_job *p = (purge_job *)j;
    store_session_purge(p->w->dep.d, now_unix());
    store_token_purge(p->w->dep.d, now_unix());
}

static void purge_done(job *j)
{
    purge_job *p = (purge_job *)j;
    p->w->purge_inflight = 0;
    free(p);
}

void web_tick(web *w)
{
    long long now = loop_now_ms();
    live_tick(w);
    pages_tick(w, now);
    web_limits_tick(w, now);
    if (!w->purge_inflight && (w->last_purge_ms == 0 || now - w->last_purge_ms >= PURGE_EVERY_MS)) {
        purge_job *p = calloc(1, sizeof *p);
        if (p) {
            p->j.run = purge_run;
            p->j.done = purge_done;
            p->w = w;
            w->purge_inflight = 1;
            w->last_purge_ms = now;
            workers_submit(w->dep.w, &p->j);
        }
    }
}

int web_wait_ms(const web *w, long long now, int max_ms)
{
    max_ms = live_wait_ms(w, now, max_ms);
    if (!w->purge_inflight) {
        long long left = w->last_purge_ms == 0 ? 0 : w->last_purge_ms + PURGE_EVERY_MS - now;
        if (left < max_ms)
            max_ms = left < 0 ? 0 : (int)left;
    }
    return max_ms;
}

size_t web_watchers(const web *w) { return w->n_subs; }

void web_set_http(web *w, http_server *http)
{
    http_stats hs;
    w->http = http;
    if (http == NULL)
        return;
    http_get_stats(http, &hs);
    if (w->max_subs > hs.max_connections / 2u)
        w->max_subs = hs.max_connections / 2u; /* a stream never gives its connection up for somebody else's page */
}

int password_ok(const char *pw)
{
    size_t n = strlen(pw);
    return n >= AUTH_MIN_PASSWORD && n <= AUTH_MAX_PASSWORD;
}

static int is_api(const http_req *r) { return slice_has_prefix(http_path(r), "/api/"); }

text_lang browser_lang(const http_req *r)
{
    slice h = http_header(r, "Accept-Language");
    char want[512];
    text_lang l;
    if (h.n == 0 || h.n >= sizeof want)
        return TEXT_ENGLISH;
    memcpy(want, h.p, h.n);
    want[h.n] = '\0';
    l = text_lang_accept(want);
    return l < 0 ? TEXT_ENGLISH : l;
}

void language_tag(text_lang l, char *out)
{
    size_t n = strlen(text_langs[l].tag);
    if (n >= STORE_LANGUAGE_MAX)
        n = 0; /* no such tag (tools/text.c refuses it) */
    memcpy(out, text_langs[l].tag, n);
    out[n] = '\0';
}

text_lang request_lang(const http_req *r, int *chosen)
{
    char tag[STORE_LANGUAGE_MAX];
    text_lang l;
    if (chosen != NULL)
        *chosen = 0;
    if (is_api(r))
        return TEXT_ENGLISH;
    if (http_cookie_get(r, LANGUAGE_COOKIE, tag, sizeof tag) == 0 && (l = text_lang_find(tag)) >= 0) {
        if (chosen != NULL)
            *chosen = 1;
        return l;
    }
    return browser_lang(r);
}

void web_handle(void *ctx, http_req *r)
{
    web *w = ctx;
    if (ops_route(w, r) || !web_admit(w, r))
        return;
    if (assets_route(r) || data_route(w, r) || api_route(w, r) || pages_route(w, r))
        return;
    respond_text(r, 404, NOSNIFF, TL(request_lang(r, NULL), web_plain_not_found));
}

/* ---- responses ---- */

void respond_text(http_req *r, int status, const char *headers, const char *text)
{
    buf b;
    buf_init(&b, 4096);
    buf_puts(&b, text);
    buf_putc(&b, '\n');
    http_respond_buf(r, status, "text/plain; charset=utf-8", headers, &b);
    buf_free(&b);
}

void respond_json(http_req *r, int status, const buf *b)
{
    /* JSON is never a document: no sniffing, no framing, nothing to load. */
    http_respond_buf(r, status, "application/json",
                     "Cache-Control: no-store\r\n" NOSNIFF
                     "Content-Security-Policy: default-src 'none'; frame-ancestors 'none'\r\n",
                     b);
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

void put_api_error(buf *b, const char *msg)
{
    buf_puts(b, "{\"version\":\"v1\",\"err\":");
    json_put_string(b, msg);
    buf_puts(b, ",\"data\":null}");
}

void respond_api_error(http_req *r, int status, const char *msg)
{
    buf b;
    buf_init(&b, 4096);
    put_api_error(&b, msg);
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
    buf_puts(&h, NOSNIFF);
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

int target_read(const http_req *r, char *out, size_t cap)
{
    char id[32];
    uint64_t v;
    if (cap < 18)
        return -1;
    if (form_or_json(r, "id", id, sizeof id) == 0 && id[0]) {
        if (strlen(id) > 16 || slice_to_u64(slice_cstr(id), 16, &v) != 0)
            return -1;
        out[0] = '#';
        memcpy(out + 1, id, strlen(id) + 1);
        return 0;
    }
    out[0] = '\0';
    return form_or_json(r, "callsign", out, cap) == 0 && out[0] ? 0 : -1;
}

static int target_id(const char *target, unsigned long long *id)
{
    uint64_t v;
    if (target[0] != '#' || slice_to_u64(slice_cstr(target + 1), 16, &v) != 0)
        return 0;
    *id = (unsigned long long)v;
    return 1;
}

int target_find(web *w, const char *target, fsd_online *o)
{
    unsigned long long id;
    if (target_id(target, &id))
        return fsd_find_id(w->dep.fsd, id, o);
    return fsd_find(w->dep.fsd, slice_cstr(target), o);
}

int target_kick(web *w, const char *target, const char *reason)
{
    unsigned long long id;
    fsd_online o;
    if (reason[0] == '\0') {
        if (target_find(w, target, &o) != 0)
            return -1;
        reason = TL(o.lang, web_disconnect_by_supervisor);
    }
    if (target_id(target, &id))
        return fsd_kick_id(w->dep.fsd, id, reason);
    return fsd_kick(w->dep.fsd, slice_cstr(target), reason);
}

int target_message(web *w, const char *target, const char *text)
{
    unsigned long long id;
    if (target_id(target, &id))
        return fsd_message_id(w->dep.fsd, id, text);
    return fsd_message(w->dep.fsd, slice_cstr(target), text);
}

int setting_allowed(const char *key, const char *value)
{
    const unsigned char *p = (const unsigned char *)value;
    int multiline = strcmp(key, SETTINGS_KEY_WELCOME) == 0, url = strcmp(key, SETTINGS_KEY_BASE_URL) == 0;
    if (!multiline && !url && strcmp(key, SETTINGS_KEY_IDENT) != 0 && strcmp(key, SETTINGS_KEY_HOSTNAME) != 0 &&
        strcmp(key, SETTINGS_KEY_LOCATION) != 0)
        return -1;
    if (url && *p) {
        size_t skip = strncmp(value, "https://", 8) == 0 ? 8 : strncmp(value, "http://", 7) == 0 ? 7 : 0;
        if (skip == 0 || p[skip] == '\0' || p[skip] == '/')
            return -1;
        for (; *p; p++)
            if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
                  strchr("-._~:/[]@%", *p) != NULL))
                return -1;
        return 0;
    }
    for (; *p; p++) {
        if ((*p == ' ' || *p == '/') && strcmp(key, SETTINGS_KEY_HOSTNAME) == 0) {
            return -1; /* a URL, not a name */
        } else if (*p == '\n' || *p == '\t') {
            if (!multiline)
                return -1;
        } else if (*p < 0x20 || *p == 0x7f || (*p == ':' && !multiline)) {
            return -1; /* ':' separates FSD and servers.txt fields */
        }
    }
    return 0;
}

int viewer_at_least(const viewer *v, int rating) { return v->authed && v->u.network_rating >= rating; }

int viewer_can_manage(const viewer *v, const store_user *t)
{
    if (!v->authed)
        return 0;
    return t->cid == v->u.cid || v->u.network_rating >= FSD_RATING_ADMINISTRATOR ||
           t->network_rating < v->u.network_rating;
}

int viewer_can_kick(const viewer *v, int cid, int max_rating)
{
    if (!v->authed || v->u.network_rating < FSD_RATING_SUPERVISOR)
        return 0;
    return cid == v->u.cid || v->u.network_rating >= FSD_RATING_ADMINISTRATOR || max_rating < v->u.network_rating;
}

static int only_digits(const char *p, size_t n)
{
    while (n > 0 && p[n - 1] >= '0' && p[n - 1] <= '9')
        n--;
    return n == 0;
}

/* An address as proxies write it: 192.0.2.1, 192.0.2.1:5678, 2001:db8::1,
 * [2001:db8::1] or [2001:db8::1]:5678. The address alone, or 0 if it is none. */
static int proxied_ip(const char *p, size_t n, char out[64])
{
    const char *end = memchr(p, ':', n), *port;
    unsigned char bytes[16];
    if (n > 0 && p[0] == '[') {
        p++;
        n--;
        end = memchr(p, ']', n);
        if (end == NULL)
            return 0;
        port = end + 1;
    } else {
        if (end == NULL || memchr(end + 1, ':', n - (size_t)(end + 1 - p)) != NULL)
            end = p + n; /* no colon, or the several of IPv6 */
        port = end;
    }
    if (port < p + n && (*port != ':' || !only_digits(port + 1, (size_t)(p + n - port - 1))))
        return 0;
    n = (size_t)(end - p);
    if (n == 0 || n > 63 || memchr(p, '\0', n) != NULL)
        return 0;
    memcpy(out, p, n);
    out[n] = '\0';
    return sock_ip_bytes(out, bytes) != 0;
}

void client_ip(const web *w, const http_req *r, char out[64])
{
    const char *peer = http_peer_ip(r);
    size_t n = strlen(peer);
    if (w->dep.trusted_proxy && sock_ip_same(peer, w->dep.trusted_proxy)) {
        /* The proxy's own line is the last one; earlier lines (and earlier
         * hops within a line) are whatever the client sent. */
        slice x = http_header_last(r, "X-Forwarded-For");
        /* The last hop is the one the proxy itself saw. */
        size_t i = x.n, end = x.n;
        while (i > 0 && x.p[i - 1] != ',')
            i--;
        while (i < end && (x.p[i] == ' ' || x.p[i] == '\t'))
            i++;
        while (end > i && (x.p[end - 1] == ' ' || x.p[end - 1] == '\t'))
            end--;
        if (end > i && proxied_ip(x.p + i, end - i, out))
            return;
    }
    if (n > 63)
        n = 63;
    memcpy(out, peer, n);
    out[n] = '\0';
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int parse_ipv4(const char *s, size_t n, unsigned char out[4])
{
    size_t i = 0;
    int part;
    for (part = 0; part < 4; part++) {
        unsigned v = 0, digits = 0;
        while (i < n && s[i] >= '0' && s[i] <= '9' && digits < 3) {
            v = v * 10 + (unsigned)(s[i++] - '0');
            digits++;
        }
        if (digits == 0 || v > 255)
            return -1;
        out[part] = (unsigned char)v;
        if (part < 3) {
            if (i >= n || s[i] != '.')
                return -1;
            i++;
        }
    }
    return i == n ? 0 : -1;
}

/* Textual IPv6 (with "::", an IPv4 tail, or a %zone) to 8 groups. */
static int parse_ipv6(const char *s, unsigned g[8])
{
    unsigned part[8];
    int n = 0, gap = -1, k;
    size_t i = 0, len = strlen(s);
    const char *zone = strchr(s, '%');
    if (zone)
        len = (size_t)(zone - s);
    if (len >= 2 && s[0] == ':' && s[1] == ':') {
        gap = 0;
        i = 2;
    } else if (len == 0 || s[0] == ':') {
        return -1;
    }
    while (i < len) {
        size_t j = i, e = i;
        unsigned v = 0;
        while (e < len && s[e] != ':')
            e++;
        if (memchr(s + i, '.', e - i)) {
            unsigned char v4[4];
            if (e != len || n > 6 || parse_ipv4(s + i, e - i, v4) != 0)
                return -1;
            part[n++] = (unsigned)v4[0] << 8 | v4[1];
            part[n++] = (unsigned)v4[2] << 8 | v4[3];
            break;
        }
        if (e == i || e - i > 4 || n >= 8)
            return -1;
        for (j = i; j < e; j++) {
            int h = hex_digit(s[j]);
            if (h < 0)
                return -1;
            v = v * 16 + (unsigned)h;
        }
        part[n++] = v;
        i = e;
        if (i < len) {
            i++; /* ':' */
            if (i < len && s[i] == ':') {
                if (gap >= 0)
                    return -1;
                gap = n;
                i++;
            } else if (i == len) {
                return -1;
            }
        }
    }
    if (gap < 0 ? n != 8 : n > 7)
        return -1;
    for (k = 0; k < 8; k++)
        g[k] = 0;
    if (gap < 0)
        gap = n;
    for (k = 0; k < gap; k++)
        g[k] = part[k];
    for (k = gap; k < n; k++)
        g[8 - (n - k)] = part[k];
    return 0;
}

void ip_key(const char *ip, char out[64])
{
    static const char hex[] = "0123456789abcdef";
    unsigned g[8];
    size_t n = strlen(ip), o = 0;
    int k;
    if (strchr(ip, ':') == NULL || parse_ipv6(ip, g) != 0) {
        if (n > 63)
            n = 63;
        memcpy(out, ip, n);
        out[n] = '\0';
        return;
    }
    if (g[0] == 0 && g[1] == 0 && g[2] == 0 && g[3] == 0 && g[4] == 0 && g[5] == 0xffff) {
        /* IPv4-mapped: the IPv4 address itself. */
        buf b;
        buf_init(&b, 64);
        for (k = 0; k < 4; k++) {
            if (k)
                buf_putc(&b, '.');
            buf_put_u64(&b, (g[6 + k / 2] >> (k % 2 ? 0 : 8)) & 0xff);
        }
        memcpy(out, b.p, b.len);
        out[b.len] = '\0';
        buf_free(&b);
        return;
    }
    for (k = 0; k < 4; k++) {
        int shift;
        for (shift = 12; shift >= 0; shift -= 4)
            out[o++] = hex[(g[k] >> shift) & 15];
        out[o++] = ':';
    }
    memcpy(out + o, ":/64", 5);
}

void client_key(const web *w, const http_req *r, char out[64])
{
    char ip[64];
    client_ip(w, r, ip);
    ip_key(ip, out);
}

static void password_settle(wreq *q)
{
    pwg_done(q->w->guard, &q->guard, q->g.ran && q->pw_outcome ? q->pw_outcome : PWG_UNCHECKED, loop_now_ms());
}

/* line: one line, not a page: the server stops, or it is the API that asked. */
static void password_busy(wreq *q, int line)
{
    if (line || q->too_many != NULL)
        respond_text(q->r, 503, NOSNIFF, TL(q->lang, web_plain_busy));
    else
        pages_note(q->w, q->r, 503, TR(web_note_busy_title), TR(web_note_busy));
}

/* The limits on attempts have decided (net/pwguard.h): check the password, or
 * answer. At once from ask_password, or when others from the same address are
 * done. */
static void password_go(pwg_try *t, int verdict)
{
    wreq *q = (wreq *)(void *)((char *)t - offsetof(wreq, guard));
    if (verdict == PWG_CHECK) {
        char ip[64];
        client_ip(q->w, q->r, ip);
        jobgate_from(&q->g, ip);
        q->g.first = t->known;
        if (jobgate_submit(q->w->pw_gate, &q->g) == JOBGATE_OK)
            return;
        q->g.ran = 0;
        password_settle(q);
        password_busy(q, 0);
    } else if (verdict == PWG_GONE) {
        password_busy(q, 1);
    } else if (q->too_many) {
        buf b;
        buf_init(&b, 4096);
        q->too_many(&b, q->lang, verdict);
        http_respond_buf(q->r, 429, "application/json", "Retry-After: 60\r\n" NOSNIFF, &b);
        buf_free(&b);
    } else {
        pages_note(q->w, q->r, 429, TR(web_note_too_many_title),
                   verdict == PWG_ACCOUNT     ? TR(web_note_guessed)
                   : verdict == PWG_TOO_OFTEN ? TR(web_note_too_often)
                                              : TR(web_note_too_many));
    }
    wreq_free(q);
}

void ask_password(wreq *q, int cid, wreq_fn work, wreq_fn finish)
{
    char ip[64];
    int verdict;
    q->work = work;
    q->finish = finish;
    q->pw_job = 1;
    q->pw_outcome = 0;
    q->g.owner = q->w;
    q->g.then = JOBGATE_PLAIN;
    q->guard.cid = cid;
    q->guard.lane = PWG_LANE_WEB;
    q->guard.password = 1;
    q->guard.owner = q->w;
    q->guard.go = password_go;
    client_ip(q->w, q->r, ip);
    verdict = pwg_ask(q->w->guard, &q->guard, ip, loop_now_ms());
    if (verdict != PWG_WAIT)
        password_go(&q->guard, verdict);
}

int start_password_job(web *w, http_req *r, int cid, wreq_fn work, wreq_fn finish, too_many_fn too_many)
{
    wreq *q = wreq_new(w, r, work, finish);
    if (q == NULL)
        return 0;
    q->too_many = too_many;
    ask_password(q, cid, work, finish);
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
                store_user_get(q->w->dep.d, c.cid, &v->u) == 0 && v->u.token_epoch == c.epoch) {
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
            if (store_session_get(q->w->dep.d, v->sid_hash, &cid, csrf, &exp) == 0 && exp > now &&
                store_user_get(q->w->dep.d, cid, &v->u) == 0) {
                v->authed = 1;
                v->via_session = 1;
                hex_encode(csrf, 32, v->csrf);
                v->csrf[64] = '\0';
            }
        }
    }
    if (v->authed && v->u.network_rating < FSD_RATING_OBSERVER)
        v->authed = 0; /* suspended or inactive accounts cannot use the web either */
    if (v->authed && v->via_session && !is_api(q->r)) {
        char tag[STORE_LANGUAGE_MAX];
        text_lang l;
        if (store_language_get(q->w->dep.d, v->u.cid, tag, sizeof tag) == 0 && (l = text_lang_find(tag)) >= 0) {
            q->lang = l;
            q->lang_chosen = q->lang_kept = 1;
        }
    }
    /* CSRF: form posts made with a cookie session must carry its token. */
    if (v->via_session && slice_eq_cstr(http_method(q->r), "POST")) {
        char got[80];
        if (http_form_get(http_body(q->r), "csrf", got, sizeof got) != 0 || strlen(got) != 64 ||
            !crypto_equal(got, v->csrf, 64)) {
            v->authed = 0;
            q->why = TR(web_flash_form_expired);
        }
    }
}

int web_password(wreq *q, int cid, const char *pw, int below, store_user *u)
{
    size_t n = strlen(pw);
    if (q->pw.rc == 0) {
        q->pw.rc = auth_password(q->w->dep.a, &q->pw.state, cid, slice_make(pw, n), below, u);
        if (q->pw.rc == AUTH_NEXT_CHECK) {
            q->pw.cid = cid;
            q->pw.below = below;
            memcpy(q->pw.text, pw, n + 1u);
            q->g.then = JOBGATE_CHECK;
        }
    } else if (q->pw.rc == AUTH_NEXT_PLAIN) {
        q->pw.rc = auth_password(q->w->dep.a, &q->pw.state, q->pw.cid, slice_make(pw, n), below, u);
    }
    if (q->pw.rc <= 0) /* for the limits on attempts; if the store failed nobody knows */
        q->pw_outcome = q->pw.rc == 0 ? PWG_RIGHT : q->pw.rc == AUTH_WRONG ? PWG_WRONG : PWG_UNCHECKED;
    return q->pw.rc;
}

void account_gone(wreq *q)
{
    const web_deps *d = &q->w->dep;
    if (q->gone_cid == 0 || (d->v2 != NULL && v2srv_cfg(d->v2)->hooks.login != NULL))
        return; /* on an edge the accounts here are not those that people connect with */
    /* Not whoever has logged in since. */
    (void)fsd_disconnect_older(d->fsd, q->gone_cid, q->gone_epoch, v2srv_account_text(q->gone_why));
    v2srv_account_changed(d->v2, q->gone_cid, q->gone_epoch, q->gone_why);
}

static void kept(char *mine, const char *was, const char *now, size_t cap)
{
    if (strcmp(mine, was) == 0)
        memcpy(mine, now, cap);
}

int account_save(wreq *q, const store_user *was, int pw_changed)
{
    store_user now, *u = &q->user;
    if (store_user_get(q->w->dep.d, was->cid, &now) != 0)
        return -1;
    if (!viewer_can_manage(&q->v, &now))
        return ACCOUNT_REFUSED;
    if (!pw_changed)
        memcpy(u->password_hash, now.password_hash, sizeof u->password_hash);
    kept(u->first_name, was->first_name, now.first_name, sizeof u->first_name);
    kept(u->last_name, was->last_name, now.last_name, sizeof u->last_name);
    kept(u->email, was->email, now.email, sizeof u->email);
    if (u->network_rating == was->network_rating)
        u->network_rating = now.network_rating;
    if (u->pilot_rating == was->pilot_rating)
        u->pilot_rating = now.pilot_rating;
    u->token_epoch = now.token_epoch;
    if (!pw_changed && u->network_rating >= now.network_rating)
        return store_user_update(q->w->dep.d, u) == 0 ? 0 : -1;
    u->token_epoch++; /* invalidates the user's JWTs */
    if (store_user_update(q->w->dep.d, u) != 0)
        return -1;
    /* Keep the editor's own session when they edit themselves on the website. */
    auth_revoke_sessions(q->w->dep.a, u->cid,
                         u->cid == q->v.u.cid && q->v.via_session && !is_api(q->r) ? q->v.sid_hash : NULL, pw_changed);
    q->gone_cid = u->cid;
    q->gone_epoch = (unsigned)u->token_epoch;
    q->gone_why = V2SRV_ACCOUNT_CHANGED;
    return 0;
}

static void job_run(job *j)
{
    wreq *q = (wreq *)j;
    if (q->pw_job && q->pw.rc == AUTH_NEXT_CHECK) { /* the check alone: no store, no page */
        q->pw.rc = auth_password(q->w->dep.a, &q->pw.state, q->pw.cid, slice_cstr(q->pw.text), q->pw.below, &q->user);
        crypto_wipe_mem(q->pw.text, sizeof q->pw.text);
        if (q->pw.rc == AUTH_WRONG)
            q->pw_outcome = PWG_WRONG; /* it was tried, whatever becomes of the request */
        q->g.then = JOBGATE_PLAIN; /* right or wrong */
        return;
    }
    if (q->pw_job) { /* perhaps the second time */
        memset(&q->v, 0, sizeof q->v);
        q->why = NULL;
    }
    resolve_viewer(q);
    if (q->work)
        q->work(q);
}

static void job_done(job *j)
{
    wreq *q = (wreq *)j;
    if (q->pw_job)
        password_settle(q);
    web_work_done(q->w, q);
    if (q->v.authed)
        http_set_known(q->r);
    if (q->pw_job && !q->g.ran) { /* no place for its check, or the server stops */
        password_busy(q, !q->g.busy);
        wreq_free(q);
        return;
    }
    q->finish(q);
}

wreq *wreq_new(web *w, http_req *r, wreq_fn work, wreq_fn finish)
{
    wreq *q = calloc(1, sizeof *q);
    slice auth_h;
    if (q == NULL) {
        respond_text(r, 503, NOSNIFF, TL(request_lang(r, NULL), web_plain_out_of_memory));
        return NULL;
    }
    q->g.base.run = job_run;
    q->g.base.done = job_done;
    q->w = w;
    q->r = r;
    q->lang = request_lang(r, &q->lang_chosen);
    if (!is_api(r))
        http_set_lang(r, q->lang);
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

void wreq_free(wreq *q)
{
    buf_free(&q->out);
    free(q->extra);
    crypto_wipe_mem(&q->pw, sizeof q->pw);
    free(q);
}

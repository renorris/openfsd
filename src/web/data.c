/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Public data: VATSIM-style status/servers files, the v3 datafeed, a live
 * snapshot (/api/v1/online) and the Server-Sent Events stream (/api/v1/live).
 */
#include <stdlib.h>
#include <string.h>

#include "core/json.h"
#include "text/web.h"
#include "web/internal.h"

#define FEED_MIN_AGE_MS 5000
#define LIVE_PING_MS 15000
#define LIVE_EVERY_MS 1000 /* changes are sent together this often (web_tick) */
#define SNAP_MIN_AGE_MS 1000

/* ---- JSON for one client ---- */

/* Hours or minutes from a pilot-supplied $FP field as exactly two digits.
 * The field is client text: anything but digits is dropped (it goes inside a
 * JSON string unescaped), and only the first two digits count. */
static void put_two_digits(buf *b, slice f)
{
    char d[2] = {'0', '0'};
    size_t i, n = 0;
    for (i = 0; i < f.n && n < 2; i++)
        if (f.p[i] >= '0' && f.p[i] <= '9')
            d[n++] = f.p[i];
    if (n == 1) {
        d[1] = d[0];
        d[0] = '0';
    }
    buf_put(b, d, 2);
}

/* $FP fields after the recipient: rules:aircraft:tas:dep:deptime:actdeptime:
 * alt:dest:hrs_enroute:min_enroute:hrs_fuel:min_fuel:altn:remarks:route */
static void put_flight_plan(buf *b, const char *fp, const char *transponder)
{
    slice f[15];
    size_t nf = 0;
    const char *p = fp, *colon;
    static const char *const names[] = {"flight_rules", "aircraft", "cruise_tas", "departure", "deptime",
                                        NULL,           "altitude", "arrival",    NULL,        NULL,
                                        NULL,           NULL,       "alternate",  "remarks"};
    size_t i;
    while (nf < 14 && (colon = strchr(p, ':')) != NULL) {
        f[nf++] = slice_make(p, (size_t)(colon - p));
        p = colon + 1;
    }
    f[nf++] = slice_cstr(p); /* route: the rest, colons and all */
    if (nf < 15)
        return;
    buf_puts(b, ",\"flight_plan\":{");
    for (i = 0; i < 14; i++) {
        if (names[i] == NULL)
            continue;
        json_put_string(b, names[i]);
        buf_putc(b, ':');
        json_put_string_n(b, f[i].p, f[i].n);
        buf_putc(b, ',');
    }
    {
        /* aircraft_short: type without equipment suffixes, e.g. "H/B744/L" -> "B744" */
        slice ac = f[1];
        const char *slash = memchr(ac.p, '/', ac.n);
        slice t = ac;
        if (slash && ac.n > 2 && ac.p[1] == '/')
            t = slice_drop(ac, 2);
        slash = memchr(t.p, '/', t.n);
        if (slash)
            t.n = (size_t)(slash - t.p);
        buf_puts(b, "\"aircraft_faa\":");
        json_put_string_n(b, ac.p, ac.n);
        buf_puts(b, ",\"aircraft_short\":");
        json_put_string_n(b, t.p, t.n);
    }
    buf_puts(b, ",\"enroute_time\":\"");
    put_two_digits(b, f[8]);
    put_two_digits(b, f[9]);
    buf_puts(b, "\",\"fuel_time\":\"");
    put_two_digits(b, f[10]);
    put_two_digits(b, f[11]);
    buf_puts(b, "\",\"route\":");
    json_put_string_n(b, f[14].p, f[14].n);
    buf_puts(b, ",\"revision_id\":0,\"assigned_transponder\":");
    json_put_string(b, transponder ? transponder : "0000");
    buf_putc(b, '}');
}

/* A session id as JSON: 16 lowercase hex digits, a string (it does not fit
 * a double). */
static void put_session_id(buf *b, unsigned long long id)
{
    static const char hex[] = "0123456789abcdef";
    char t[18];
    int k;
    t[0] = '"';
    for (k = 0; k < 16; k++)
        t[1 + k] = hex[(id >> (60 - 4 * k)) & 15u];
    t[17] = '"';
    buf_put(b, t, sizeof t);
}

/* One client for the public feeds. Fields follow VATSIM's public datafeed:
 * CID, name and the rating the client connected with are public there too.
 * The account's maximum rating (and so which CIDs are supervisors or
 * administrators) is not, and neither is the client's IP address. */
void put_online_json(buf *b, const fsd_online *o, const char *server_ident)
{
    buf_puts(b, "{\"kind\":");
    buf_puts(b, o->is_atc ? "\"atc\"" : "\"pilot\"");
    buf_puts(b, ",\"id\":");
    put_session_id(b, o->id);
    buf_puts(b, ",\"callsign\":");
    json_put_string(b, o->callsign);
    buf_puts(b, ",\"cid\":");
    buf_put_i64(b, o->cid);
    buf_puts(b, ",\"name\":");
    json_put_string(b, o->real_name);
    buf_puts(b, ",\"network_rating\":");
    buf_put_i64(b, o->rating);
    buf_puts(b, ",\"latitude\":");
    buf_put_fixed(b, o->lat, 5);
    buf_puts(b, ",\"longitude\":");
    buf_put_fixed(b, o->lon, 5);
    buf_puts(b, ",\"logon_time\":\"");
    put_rfc3339(b, o->logon_unix);
    buf_puts(b, "\",\"last_updated\":\"");
    put_rfc3339(b, o->last_update_unix);
    buf_puts(b, "\",\"server\":");
    json_put_string(b, server_ident);
    buf_puts(b, ",\"client\":");
    json_put_string(b, o->client_name);
    buf_puts(b, o->v2 ? ",\"v2\":true" : ",\"v2\":false");
    if (o->is_atc) {
        buf_puts(b, ",\"frequency\":");
        json_put_string(b, o->frequency[0] ? o->frequency : "199.998");
        buf_puts(b, ",\"facility\":");
        buf_put_i64(b, o->facility);
        buf_puts(b, ",\"visual_range\":");
        buf_put_i64(b, o->vis_range_nm);
        buf_puts(b, ",\"text_atis\":[]");
    } else {
        buf_puts(b, ",\"altitude\":");
        buf_put_i64(b, o->altitude);
        buf_puts(b, ",\"groundspeed\":");
        buf_put_i64(b, o->groundspeed);
        buf_puts(b, ",\"heading\":");
        buf_put_i64(b, o->heading);
        buf_puts(b, ",\"transponder\":");
        json_put_string(b, o->transponder);
        buf_puts(b, ",\"pilot_rating\":0,\"military_rating\":0,\"qnh_i_hg\":29.92,\"qnh_mb\":1013");
        if (o->flight_plan)
            put_flight_plan(b, o->flight_plan, o->transponder);
    }
    buf_putc(b, '}');
}

/* ---- datafeed ---- */

typedef struct {
    buf *b;
    const char *ident;
    int want_atc;
    int first;
    int *cids;
    size_t n_cids, cap_cids;
} feed_ctx;

static void feed_each(void *ctx, const fsd_online *o)
{
    feed_ctx *f = ctx;
    if (o->is_atc != f->want_atc)
        return;
    if (!f->first)
        buf_putc(f->b, ',');
    f->first = 0;
    put_online_json(f->b, o, f->ident);
    if (f->n_cids < f->cap_cids)
        f->cids[f->n_cids++] = o->cid;
}

static int cmp_int(const void *a, const void *b)
{
    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

static void build_feed(web *w, buf *b)
{
    settings_data sd;
    feed_ctx f;
    size_t i, unique = 0, total = fsd_count(w->dep.fsd);
    settings_get(w->dep.s, &sd);
    memset(&f, 0, sizeof f);
    f.b = b;
    f.ident = sd.server_ident;
    f.cap_cids = total;
    f.cids = total ? malloc(total * sizeof *f.cids) : NULL;
    if (f.cids == NULL)
        f.cap_cids = 0;

    buf_reset(b);
    buf_puts(b, "{\"general\":{\"version\":3,\"update_timestamp\":\"");
    put_rfc3339(b, now_unix());
    buf_puts(b, "\",\"connected_clients\":");
    buf_put_u64(b, total);
    buf_puts(b, ",\"unique_users\":");
    /* Render the client lists into tmp first: unique_users comes before them. */
    {
        buf tmp;
        buf_init(&tmp, b->limit);
        f.b = &tmp;
        f.first = 1;
        f.want_atc = 0;
        buf_puts(&tmp, "},\"pilots\":[");
        fsd_each_online(w->dep.fsd, feed_each, &f);
        buf_puts(&tmp, "],\"controllers\":[");
        f.first = 1;
        f.want_atc = 1;
        fsd_each_online(w->dep.fsd, feed_each, &f);
        buf_puts(&tmp, "]}");
        if (f.n_cids)
            qsort(f.cids, f.n_cids, sizeof *f.cids, cmp_int);
        for (i = 0; i < f.n_cids; i++)
            if (i == 0 || f.cids[i] != f.cids[i - 1])
                unique++;
        buf_put_u64(b, unique);
        buf_put(b, tmp.p, tmp.len);
        if (tmp.err)
            b->err = 1;
        buf_free(&tmp);
    }
    free(f.cids);
}

static void serve_feed(web *w, http_req *r)
{
    long long now = loop_now_ms();
    unsigned long gen = fsd_generation(w->dep.fsd);
    buf etag, h;
    if (w->feed == NULL || (gen != w->feed_gen && now - w->feed_ms >= FEED_MIN_AGE_MS)) {
        buf b;
        buf_init(&b, 64u * 1024 * 1024);
        build_feed(w, &b);
        http_shared_free(w->feed);
        w->feed = http_shared_new(&b);
        buf_free(&b);
        w->feed_gen = gen;
        w->feed_ms = now;
    }
    if (w->feed == NULL) {
        respond_text(r, 500, NOSNIFF, TL(request_lang(r, NULL), web_plain_no_datafeed));
        return;
    }
    buf_init(&etag, 32);
    buf_putc(&etag, '"');
    buf_put_u64(&etag, w->feed_gen);
    buf_putc(&etag, '"');
    buf_init(&h, 256);
    buf_puts(&h, "Cache-Control: public, max-age=5\r\nAccess-Control-Allow-Origin: *\r\n" NOSNIFF "ETag: ");
    buf_put(&h, etag.p, etag.len);
    buf_puts(&h, "\r\n");
    buf_putc(&h, '\0');
    if (slice_eq(http_header(r, "If-None-Match"), buf_slice(&etag)))
        http_respond(r, 304, NULL, h.p, NULL, 0);
    else
        http_respond_shared(r, 200, "application/json", h.p, "", w->feed, "");
    buf_free(&etag);
    buf_free(&h);
}

size_t web_feed_bytes(const web *w) { return w->feed != NULL ? http_shared_body(w->feed).n : 0; }
size_t web_snapshot_bytes(const web *w) { return w->snap != NULL ? http_shared_body(w->snap).n : 0; }

/* ---- status and servers files ---- */

static void base_url(const http_req *r, const settings_data *sd, buf *out)
{
    slice host, proto;
    if (sd->api_base_url[0]) {
        size_t n = strlen(sd->api_base_url);
        while (n > 0 && sd->api_base_url[n - 1] == '/')
            n--;
        buf_put(out, sd->api_base_url, n);
        return;
    }
    host = http_header(r, "Host");
    proto = http_header(r, "X-Forwarded-Proto");
    buf_puts(out, slice_eq_cstr(proto, "https") ? "https://" : "http://");
    if (host.n == 0)
        host = slice_cstr("localhost");
    /* Host is client-controlled: keep only hostname characters. */
    {
        size_t i;
        for (i = 0; i < host.n && i < 255; i++) {
            char c = host.p[i];
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                c == '-' || c == ':' || c == '[' || c == ']')
                buf_putc(out, c);
        }
    }
}

static void serve_status_txt(web *w, http_req *r)
{
    settings_data sd;
    buf b, u;
    settings_get(w->dep.s, &sd);
    buf_init(&u, 1024);
    base_url(r, &sd, &u);
    buf_putc(&u, '\0');
    buf_init(&b, 8192);
    buf_puts(&b, "; IMPORTANT NOTE: This file can change as data sources change. Please check at regular intervals.\r\n"
                 ";\r\n; PEOPLE UTILISING THIS FEED ARE STRONGLY ENCOURAGED TO MIGRATE TO ");
    buf_puts(&b, u.p);
    buf_puts(&b, "/api/v1/data/status.json\r\n;\r\n; Data formats are:\r\n;\r\n"
                 "; 120128:NOTCP - used by WhazzUp only\r\n; json3        - JSON Data Version 3\r\n"
                 "; url1         - URLs where servers list data files are available. Please choose one randomly "
                 "every time\r\n;\r\n;\r\n120218:NOTCP\r\n;\r\njson3=");
    buf_puts(&b, u.p);
    buf_puts(&b, "/api/v1/data/openfsd-data.json\r\n;\r\nurl1=");
    buf_puts(&b, u.p);
    buf_puts(&b, "/api/v1/data/openfsd-servers.txt\r\n;\r\nservers.live=");
    buf_puts(&b, u.p);
    buf_puts(&b, "/api/v1/data/openfsd-servers.txt\r\n;\r\nvoice0=afv\r\n;\r\n; END\r\n");
    http_respond_buf(r, 200, "text/plain; charset=utf-8", sd.api_base_url[0] ? NOSNIFF : NOSNIFF "Vary: Host\r\n", &b);
    buf_free(&b);
    buf_free(&u);
}

static void serve_status_json(web *w, http_req *r)
{
    settings_data sd;
    buf b, u;
    static const char *const keys[] = {"v3", "servers", "servers_sweatbox", "servers_all"};
    static const char *const paths[] = {"openfsd-data.json", "openfsd-servers.json", "sweatbox-servers.json",
                                        "all-servers.json"};
    size_t i;
    settings_get(w->dep.s, &sd);
    buf_init(&u, 1024);
    base_url(r, &sd, &u);
    buf_init(&b, 4096);
    buf_puts(&b, "{\"data\":{");
    for (i = 0; i < 4; i++) {
        size_t base = u.len;
        if (i)
            buf_putc(&b, ',');
        json_put_string(&b, keys[i]);
        buf_puts(&b, ":[");
        buf_puts(&u, "/api/v1/data/");
        buf_puts(&u, paths[i]);
        json_put_string_n(&b, u.p, u.len);
        u.len = base;
        buf_putc(&b, ']');
    }
    buf_puts(&b, "}}");
    http_respond_buf(r, 200, "application/json",
                     sd.api_base_url[0] ? "Access-Control-Allow-Origin: *\r\n" NOSNIFF
                                        : "Access-Control-Allow-Origin: *\r\n" NOSNIFF "Vary: Host\r\n",
                     &b);
    buf_free(&b);
    buf_free(&u);
}

static void put_server_json(buf *b, const settings_data *sd, const char *ident, int sweatbox)
{
    buf_puts(b, "{\"ident\":");
    json_put_string(b, ident);
    buf_puts(b, ",\"hostname_or_ip\":");
    json_put_string(b, sd->server_hostname);
    buf_puts(b, ",\"location\":");
    json_put_string(b, sd->server_location);
    buf_puts(b, ",\"name\":");
    json_put_string(b, sd->server_ident);
    buf_puts(b, ",\"clients_connection_allowed\":99,\"client_connections_allowed\":true,\"is_sweatbox\":");
    buf_puts(b, sweatbox ? "true}" : "false}");
}

static void serve_servers_json(web *w, http_req *r, int sweatbox)
{
    settings_data sd;
    buf b;
    settings_get(w->dep.s, &sd);
    buf_init(&b, 4096);
    buf_putc(&b, '[');
    put_server_json(&b, &sd, sd.server_ident, sweatbox);
    buf_putc(&b, ',');
    put_server_json(&b, &sd, "AUTOMATIC", sweatbox);
    buf_putc(&b, ']');
    http_respond_buf(r, 200, "application/json", "Access-Control-Allow-Origin: *\r\n" NOSNIFF, &b);
    buf_free(&b);
}

static void put_server_txt(buf *b, const settings_data *sd, const char *ident)
{
    buf_puts(b, ident);
    buf_putc(b, ':');
    buf_puts(b, sd->server_hostname);
    buf_putc(b, ':');
    buf_puts(b, sd->server_location);
    buf_putc(b, ':');
    buf_puts(b, sd->server_ident);
    buf_puts(b, ":99:");
}

static void serve_servers_txt(web *w, http_req *r)
{
    settings_data sd;
    buf b;
    char stamp[32];
    size_t i, k = 0;
    settings_get(w->dep.s, &sd);
    buf_init(&b, 4096);
    {
        buf t;
        buf_init(&t, 64);
        put_rfc3339(&t, now_unix()); /* 2026-12-11T22:15:24Z -> 20261211221524 */
        for (i = 0; i < t.len && k < sizeof stamp - 1; i++)
            if (t.p[i] >= '0' && t.p[i] <= '9')
                stamp[k++] = t.p[i];
        stamp[k] = '\0';
        buf_free(&t);
    }
    buf_puts(&b, "!GENERAL:\r\nVERSION = 8\r\nRELOAD = 2\r\nUPDATE = ");
    buf_puts(&b, stamp);
    buf_puts(&b, "\r\nATIS ALLOW MIN = 5\r\nCONNECTED CLIENTS = ");
    buf_put_u64(&b, fsd_count(w->dep.fsd));
    buf_puts(&b, "\r\n;\r\n;\r\n!SERVERS:\r\n");
    put_server_txt(&b, &sd, sd.server_ident);
    buf_puts(&b, "\r\n");
    put_server_txt(&b, &sd, "AUTOMATIC");
    buf_puts(&b, "\r\n;\r\n;   END\r\n");
    http_respond_buf(r, 200, "text/plain; charset=utf-8", NOSNIFF, &b);
    buf_free(&b);
}

/* ---- live stream ---- */

struct live_sub {
    web *w;
    http_req *r;
    ipcount_who *who; /* whose it is */
    live_sub *next;
};

static void live_unlink(web *w, live_sub *s)
{
    live_sub **pp;
    for (pp = &w->subs; *pp; pp = &(*pp)->next) {
        if (*pp == s) {
            *pp = s->next;
            w->n_subs--;
            ipcount_leave(&w->watching, s->who);
            break;
        }
    }
}

static void live_on_close(void *ud)
{
    live_sub *s = ud;
    live_unlink(s->w, s);
    free(s);
}

typedef struct {
    buf *b;
    const char *ident;
    int first;
} snap_ctx;

static void snap_each(void *ctx, const fsd_online *o)
{
    snap_ctx *c = ctx;
    if (!c->first)
        buf_putc(c->b, ',');
    c->first = 0;
    put_online_json(c->b, o, c->ident);
}

static void build_snapshot(web *w, buf *b, int sse)
{
    settings_data sd;
    snap_ctx c;
    settings_get(w->dep.s, &sd);
    c.b = b;
    c.ident = sd.server_ident;
    c.first = 1;
    if (sse)
        buf_puts(b, "event: snapshot\ndata: ");
    buf_puts(b, "{\"server\":");
    json_put_string(b, sd.server_ident);
    buf_puts(b, ",\"time\":\"");
    put_rfc3339(b, now_unix());
    buf_puts(b, "\",\"clients\":[");
    fsd_each_online(w->dep.fsd, snap_each, &c);
    buf_puts(b, "]}");
    if (sse)
        buf_puts(b, "\n\n");
}

/* The cached snapshot JSON, rebuilt only when needed. Building it walks
 * every client, so it is shared rather than rebuilt per request:
 * /api/v1/online may be up to SNAP_MIN_AGE_MS old. A new live subscriber
 * needs a snapshot that the deltas it will receive continue from: one built
 * since the last delta went out, with no change dropped since. */
static http_shared *live_snapshot(web *w, int for_stream)
{
    long long now = loop_now_ms();
    unsigned long gen = fsd_generation(w->dep.fsd);
    int ok = w->snap != NULL && gen == w->snap_gen;
    if (!ok && w->snap != NULL)
        ok = for_stream ? w->snap_tracked : now - w->snap_ms < SNAP_MIN_AGE_MS;
    if (!ok) {
        buf b;
        buf_init(&b, 64u * 1024 * 1024);
        build_snapshot(w, &b, 0);
        http_shared_free(w->snap);
        w->snap = http_shared_new(&b);
        buf_free(&b);
        w->snap_gen = gen;
        w->snap_ms = now;
        w->snap_tracked = w->n_subs > 0;
    }
    return w->snap;
}

/* Is there a place for one more of who, who is counted already? When all are
 * taken, whoever has the most gives up their oldest: first the /48 that has the
 * most, in it the address. Not if the newcomer would then be the one with the
 * most: so nobody can take them all, and nobody loses one while some are left. */
static int live_place(web *w, ipcount_who *who)
{
    live_sub *s, *old = NULL;
    ipcount_who *most = who;
    if (w->n_subs < w->max_subs)
        return 1;
    for (s = w->subs; s; s = s->next) {
        int more = ipcount_cmp(s->who, most, 0);
        if (more > 0 || (more == 0 && most != who && s->who->site == most->site)) { /* as many: the older, */
            most = s->who;                                                         /* which is behind */
            old = s;
        }
    }
    if (old == NULL)
        return 0;
    live_unlink(w, old);
    http_stream_end(old->r); /* live.js asks again in a while */
    free(old);
    return 1;
}

static void serve_live(web *w, http_req *r)
{
    live_sub *s;
    http_shared *snap;
    char ip[64];
    uint64_t net;
    int v6;
    ipcount_who *who;
    static const char head[] = "retry: 3000\nevent: snapshot\ndata: ";
    if (http_is_head(r)) {
        http_respond(r, 200, "text/event-stream", "Cache-Control: no-cache\r\n" NOSNIFF, NULL, 0);
        return;
    }
    client_ip(w, r, ip);
    v6 = sock_ip_net(ip, &net) == 1;
    who = ipcount_join(&w->watching, net, v6);
    if (who == NULL || !live_place(w, who)) {
        ipcount_leave(&w->watching, who);
        respond_text(r, 503, "Retry-After: 5\r\n" NOSNIFF, TL(request_lang(r, NULL), web_plain_too_many_live));
        return;
    }
    s = calloc(1, sizeof *s);
    if (s == NULL) {
        ipcount_leave(&w->watching, who);
        respond_text(r, 503, NOSNIFF, TL(request_lang(r, NULL), web_plain_out_of_memory));
        return;
    }
    s->w = w;
    s->r = r;
    s->who = who;
    /* stream_begin never writes, so on_close cannot run before we link s. */
    if (http_stream_begin(r, "text/event-stream", "X-Accel-Buffering: no\r\n" NOSNIFF, live_on_close, s) != 0) {
        free(s); /* on_close was not installed */
        ipcount_leave(&w->watching, who);
        respond_text(r, 503, NOSNIFF, TL(request_lang(r, NULL), web_plain_closed)); /* frees r */
        return;
    }
    s->next = w->subs;
    w->subs = s;
    w->n_subs++;
    snap = live_snapshot(w, 1);
    /* On a failed write on_close has already unlinked and freed s. */
    if (snap && http_stream_write(r, head, sizeof head - 1) == 0)
        http_stream_write_shared(r, "", snap, "\n\n");
}

static int find_id(const unsigned long long *list, size_t n, unsigned long long id)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (list[i] == id)
            return (int)i;
    return -1;
}

static int find_gone(const live_gone *list, size_t n, unsigned long long id)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (list[i].id == id)
            return (int)i;
    return -1;
}

/* Changes are keyed by session id: two v2 sessions may share a callsign. */
void live_on_event(void *ctx, fsd_event ev, const fsd_online *o)
{
    web *w = ctx;
    int i;
    size_t n = strlen(o->callsign);
    if (w->n_subs == 0 || w->overflow || n >= 16) {
        w->snap_tracked = 0; /* this change is not queued for anyone */
        return;
    }
    if (ev == FSD_EVENT_LOGOUT) {
        i = find_id(w->dirty, w->n_dirty, o->id);
        if (i >= 0)
            w->dirty[i] = w->dirty[--w->n_dirty];
        if (find_gone(w->gone, w->n_gone, o->id) < 0) {
            if (w->n_gone >= LIVE_MAX_DIRTY) {
                w->overflow = 1;
                return;
            }
            w->gone[w->n_gone].id = o->id;
            memcpy(w->gone[w->n_gone].callsign, o->callsign, n + 1);
            w->n_gone++;
        }
        return;
    }
    i = find_gone(w->gone, w->n_gone, o->id);
    if (i >= 0)
        w->gone[i] = w->gone[--w->n_gone];
    if (find_id(w->dirty, w->n_dirty, o->id) < 0) {
        if (w->n_dirty >= LIVE_MAX_DIRTY) {
            w->overflow = 1;
            return;
        }
        w->dirty[w->n_dirty++] = o->id;
    }
}

static void broadcast(web *w, buf *b)
{
    live_sub *s, *next;
    http_shared *all = http_shared_new(b); /* a few hundred KB for each reader otherwise */
    for (s = w->subs; s && all != NULL; s = next) {
        next = s->next;
        http_stream_write_shared(s->r, "", all, "");
    }
    http_shared_free(all);
}

void live_tick(web *w)
{
    long long now = loop_now_ms();
    buf b;
    size_t i;
    w->live_ms = now;
    if (w->n_subs == 0) {
        w->n_dirty = w->n_gone = 0;
        w->overflow = 0;
        return;
    }
    buf_init(&b, 64u * 1024 * 1024);
    if (w->overflow) {
        build_snapshot(w, &b, 1);
    } else if (w->n_dirty || w->n_gone) {
        settings_data sd;
        int first = 1;
        settings_get(w->dep.s, &sd);
        buf_puts(&b, "event: delta\ndata: {\"upsert\":[");
        for (i = 0; i < w->n_dirty; i++) {
            fsd_online o;
            if (fsd_find_id(w->dep.fsd, w->dirty[i], &o) != 0)
                continue;
            if (!first)
                buf_putc(&b, ',');
            first = 0;
            put_online_json(&b, &o, sd.server_ident);
        }
        buf_puts(&b, "],\"remove\":[");
        for (i = 0; i < w->n_gone; i++) {
            if (i)
                buf_putc(&b, ',');
            json_put_string(&b, w->gone[i].callsign);
        }
        buf_puts(&b, "],\"remove_ids\":[");
        for (i = 0; i < w->n_gone; i++) {
            if (i)
                buf_putc(&b, ',');
            put_session_id(&b, w->gone[i].id);
        }
        buf_puts(&b, "]}\n\n");
    } else if (now - w->last_ping_ms >= LIVE_PING_MS) {
        buf_puts(&b, ": ping\n\n");
    }
    if (b.len && !b.err) {
        broadcast(w, &b);
        w->last_ping_ms = now;
    }
    buf_free(&b);
    if (w->overflow || w->n_dirty || w->n_gone)
        w->snap_tracked = 0; /* those changes went out; the snapshot predates them */
    w->n_dirty = w->n_gone = 0;
    w->overflow = 0;
}

int live_wait_ms(const web *w, long long now, int max_ms)
{
    long long left;
    if (w->n_subs == 0)
        return max_ms;
    left = w->overflow || w->n_dirty || w->n_gone ? w->live_ms + LIVE_EVERY_MS - now : w->last_ping_ms + LIVE_PING_MS - now;
    return left <= 0 ? 0 : left < max_ms ? (int)left : max_ms;
}

void live_free(web *w)
{
    live_sub *s = w->subs, *next;
    for (; s; s = next) {
        next = s->next;
        s->r = NULL;
        ipcount_leave(&w->watching, s->who);
        free(s);
    }
    w->subs = NULL;
    w->n_subs = 0;
}

/* ---- routing ---- */

int data_route(web *w, http_req *r)
{
    slice m = http_method(r), p = http_path(r);
    if (!slice_eq_cstr(m, "GET") && !slice_eq_cstr(m, "HEAD"))
        return 0;
    if (slice_eq_cstr(p, "/api/v1/data/openfsd-data.json"))
        serve_feed(w, r);
    else if (slice_eq_cstr(p, "/api/v1/data/status.txt"))
        serve_status_txt(w, r);
    else if (slice_eq_cstr(p, "/api/v1/data/status.json"))
        serve_status_json(w, r);
    else if (slice_eq_cstr(p, "/api/v1/data/openfsd-servers.txt"))
        serve_servers_txt(w, r);
    else if (slice_eq_cstr(p, "/api/v1/data/openfsd-servers.json") || slice_eq_cstr(p, "/api/v1/data/all-servers.json"))
        serve_servers_json(w, r, 0);
    else if (slice_eq_cstr(p, "/api/v1/data/sweatbox-servers.json"))
        serve_servers_json(w, r, 1);
    else if (slice_eq_cstr(p, "/api/v1/online")) {
        http_shared *snap = live_snapshot(w, 0);
        if (snap)
            http_respond_shared(r, 200, "application/json", "Cache-Control: no-store\r\n" NOSNIFF, "", snap, "");
        else
            respond_text(r, 500, NOSNIFF, TL(request_lang(r, NULL), web_plain_no_snapshot));
    } else if (slice_eq_cstr(p, "/api/v1/live"))
        serve_live(w, r);
    else
        return 0;
    return 1;
}

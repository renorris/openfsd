/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What one address may ask the website for (docs/abuse-limits.md), and the
 * queue in front of the workers.
 *
 * The numbers. Each kind of request (internal.h) has an allowance of its own.
 * A page is 5 units; its stylesheet and script are 2 of another kind the first
 * time, its live stream 1 or a few. Somebody who opens a page five times a
 * second, which nobody does for long, uses 25 a second; a program that polls
 * the data feed every second uses 1 to 10. REQS_PER_S is forty times the first,
 * and the burst is a page for each of 300 people behind one address six times
 * over. An attacker with one address gets 1 to 3 % of a fast CPU for each kind
 * (measured, 2026-12: 20 to 130 us for a page, 2 to 30 us for the others). */
#include <string.h>

#include "core/json.h"
#include "text/web.h"
#include "web/internal.h"

#define REQS_PER_S 1000u
#define REQS_BURST 10000u
#define REQS_48 8u            /* an IPv6 /48 has so many times as much */
#define REQS_ADDRESSES 8192u  /* remembered at most, for each kind (each table: 256 KiB, while they ask) */
#define WORK_UNITS 5u         /* what a request costs that may need the database */
#define UNIT_BYTES 32768u     /* a list of who is online: a unit more for so many bytes */
#define UNIT_ROWS 64u         /* and the overview for so many rows */
#define HOLD_MS 1000          /* so long nothing is read from a connection that asked for too much */
#define BUSY_RETRY "Retry-After: 2\r\n"

#define BODY_NONE 1024u       /* a request that has no use for one */
#define BODY_PASSWORD 8192u   /* it is kept while the check of its password waits */
#define BODY_FORM 16384u      /* any other form or JSON object */
#define BODY_TEXT 65536u      /* a flight plan or a setting: long texts, each byte up to three when encoded */

#define JSON_HEADERS "Cache-Control: no-store\r\n" NOSNIFF \
                     "Content-Security-Policy: default-src 'none'; frame-ancestors 'none'\r\n"

void web_limits_init(web *w, uint64_t seed)
{
    workers_stats ws;
    int k;
    for (k = 0; k < WEB_ASKS; k++) {
        ipbudget_init(&w->asks[k].net, REQS_PER_S, REQS_BURST, REQS_ADDRESSES, seed);
        ipbudget_init(&w->asks[k].site, REQS_48 * REQS_PER_S, REQS_48 * REQS_BURST, REQS_ADDRESSES, ~seed);
    }
    workers_get_stats(w->dep.w, &ws);
    w->work.max_waiting = WORK_WAIT;
    w->work.max_running = ws.max > 1u ? ws.max - 1u : 1u;
}

void web_limits_free(web *w)
{
    wreq *q;
    int k;
    for (k = 0; k < WEB_ASKS; k++) {
        ipbudget_free(&w->asks[k].net);
        ipbudget_free(&w->asks[k].site);
    }
    while ((q = w->work.head) != NULL) { /* none: workers_stop has run them all */
        w->work.head = q->next;
        http_respond(q->r, 503, NULL, NULL, NULL, 0);
        wreq_free(q);
    }
}

void web_limits_tick(web *w, long long now_ms)
{
    int k;
    for (k = 0; k < WEB_ASKS; k++) {
        ipbudget_trim(&w->asks[k].net, now_ms);
        ipbudget_trim(&w->asks[k].site, now_ms);
    }
}

/* What pilot and controller clients ask before they connect: its errors have a
 * form of their own (docs/api/openapi.yaml). */
static int is_token_path(const http_req *r)
{
    return slice_eq_cstr(http_path(r), "/api/v1/fsd-jwt") || slice_eq_cstr(http_path(r), "/j");
}

/* headers: Retry-After. */
static void refuse(http_req *r, int status, const char *headers, text_ref page, const char *api)
{
    buf h, b;
    buf_init(&h, 512);
    buf_puts(&h, headers);
    if (!slice_has_prefix(http_path(r), "/api/") && !is_token_path(r)) {
        buf_puts(&h, NOSNIFF);
        buf_putc(&h, '\0');
        respond_text(r, status, h.err ? NULL : h.p, text_get(request_lang(r, NULL), page));
    } else {
        buf_init(&b, 4096);
        if (is_token_path(r)) {
            buf_puts(&b, "{\"success\":false,\"error_msg\":");
            json_put_string(&b, api);
            buf_putc(&b, '}');
        } else {
            put_api_error(&b, api);
        }
        buf_puts(&h, JSON_HEADERS);
        buf_putc(&h, '\0');
        http_respond_buf(r, status, "application/json", h.err ? NULL : h.p, &b);
        buf_free(&b);
    }
    buf_free(&h);
}

int web_charge(web *w, http_req *r, int kind, unsigned cost)
{
    ipbudget *mine = &w->asks[kind].net, *of_site = &w->asks[kind].site;
    char ip[64];
    uint64_t net;
    long long now = loop_now_ms(), wait, wait48 = 0;
    int v6;
    buf h;
    client_ip(w, r, ip);
    /* The machine itself: its monitoring, or a proxy that nobody has told
     * openfsd about (--trusted-proxy), which carries everybody's requests. */
    if (ip_is_loopback(ip))
        return 1;
    v6 = sock_ip_net(ip, &net) == 1;
    wait = ipbudget_wait_ms(mine, net, cost, now);
    if (v6)
        wait48 = ipbudget_wait_ms(of_site, SOCK_NET_48(net), cost, now);
    if (wait48 > wait)
        wait = wait48;
    if (wait <= 0) {
        ipbudget_take(mine, net, cost, now);
        if (v6)
            ipbudget_take(of_site, SOCK_NET_48(net), cost, now);
        return 1;
    }
    w->refused_rate++;
    if (w->dep.trusted_proxy == NULL || !sock_ip_same(http_peer_ip(r), w->dep.trusted_proxy))
        http_hold(r, HOLD_MS); /* a proxy's connection is not one client's */
    buf_init(&h, 64);
    buf_puts(&h, "Retry-After: ");
    buf_put_i64(&h, wait / 1000 + 1);
    buf_puts(&h, "\r\n");
    buf_putc(&h, '\0');
    refuse(r, 429, h.err ? "" : h.p, TR(web_plain_too_many_requests), TE(web_api_too_many_requests));
    buf_free(&h);
    return 0;
}

int web_admit(web *w, http_req *r)
{
    slice p = http_path(r);
    unsigned cost = WORK_UNITS;
    int kind = WEB_ASK_PAGE;
    if (slice_has_prefix(p, "/static/")) {
        kind = WEB_ASK_PART;
        cost = 1;
    } else if (slice_has_prefix(p, "/api/v1/data/")) {
        kind = WEB_ASK_FEED;
        cost = 1;
        if (slice_eq_cstr(p, "/api/v1/data/openfsd-data.json"))
            cost += (unsigned)(web_feed_bytes(w) / UNIT_BYTES);
    } else if (slice_eq_cstr(p, "/api/v1/online") || slice_eq_cstr(p, "/api/v1/live")) {
        kind = slice_eq_cstr(p, "/api/v1/live") ? WEB_ASK_PART : WEB_ASK_FEED;
        cost = 1 + (unsigned)(web_snapshot_bytes(w) / UNIT_BYTES);
    } else if (slice_eq_cstr(p, "/")) {
        cost += (unsigned)fsd_count(w->dep.fsd) / UNIT_ROWS;
    }
    return web_charge(w, r, kind, cost);
}

size_t web_body_max(void *ctx, const http_req *r)
{
    slice m = http_method(r), p = http_path(r);
    (void)ctx;
    if (!slice_eq_cstr(m, "POST") && !slice_eq_cstr(m, "PUT") && !slice_eq_cstr(m, "PATCH"))
        return BODY_NONE;
    if (slice_eq_cstr(p, "/settings") || slice_eq_cstr(p, "/api/v1/config/update") ||
        slice_eq_cstr(p, "/flightplans") || slice_eq_cstr(p, "/api/v1/flightplans"))
        return BODY_TEXT;
    if (slice_eq_cstr(p, "/login") || slice_eq_cstr(p, "/account/password") || slice_eq_cstr(p, "/j") ||
        slice_eq_cstr(p, "/api/v1/fsd-jwt") || slice_eq_cstr(p, "/api/v1/auth/login"))
        return BODY_PASSWORD;
    return BODY_FORM;
}

/* ---- the queue in front of the workers ----
 *
 * The workers do the logins, flight plans and the health probe too, in the
 * order they come. So the web gives them at most one request fewer than there
 * may be threads; the others wait here. Each site (an IPv4 address, an IPv6
 * /48) has one turn after the other: its first request has the next turn, its
 * second the one after that. So whoever asks for one page waits for one page of
 * each of the others, and not for the hundred that somebody else has asked for.
 * Within a /48 the /64s have the site's turns in the same way (net_turn). */

static void answer_busy(wreq *q)
{
    q->w->refused_busy++;
    refuse(q->r, 503, BUSY_RETRY, TR(web_plain_busy), TE(web_api_busy));
    wreq_free(q);
}

static void run(web *w, wreq *q)
{
    q->counted = 1;
    w->work.running++;
    workers_submit(w->dep.w, &q->g.base);
}

static void unlink_waiting(web *w, wreq *q)
{
    wreq *o, *before = NULL;
    for (o = w->work.head; o != q; o = o->next)
        before = o;
    if (before != NULL)
        before->next = q->next;
    else
        w->work.head = q->next;
    if (w->work.tail == q)
        w->work.tail = before;
    w->work.waiting--;
}

/* The site's turn is o's: the one of its requests that is first in the site
 * (or last) has it, and o waits for that one's. */
static wreq *of_the_site(web *w, wreq *o, int last)
{
    unsigned long long t = o->turn;
    wreq *q = o, *p;
    for (p = w->work.head; p != NULL; p = p->next)
        if (p->site == o->site && p->v6 == o->v6 &&
            (last ? p->net_turn > q->net_turn || (p->net_turn == q->net_turn && p->turn >= q->turn)
                  : p->net_turn < q->net_turn || (p->net_turn == q->net_turn && p->turn < q->turn)))
            q = p;
    o->turn = q->turn;
    q->turn = t;
    return q;
}

void wreq_submit(wreq *q)
{
    web *w = q->w;
    char ip[64];
    wreq *o, *last = q;
    unsigned long long in_site = 0;
    int others = 0;
    /* Nobody signed in, nothing to look up: the overview, the sign-in page,
     * a page that only says something. No worker has to do with it. */
    if (q->work == NULL && !q->bearer[0] && !q->cookie_sid[0]) {
        q->finish(q);
        return;
    }
    if (w->work.running < w->work.max_running) { /* then none waits */
        run(w, q);
        return;
    }
    client_ip(w, q->r, ip);
    q->v6 = sock_ip_net(ip, &q->net) == 1;
    q->site = q->v6 ? SOCK_NET_48(q->net) : q->net;
    q->turn = w->work.turn;
    q->net_turn = 0;
    for (o = w->work.head; o != NULL; o = o->next) {
        if (o->site != q->site || o->v6 != q->v6)
            continue;
        if (o->turn > q->turn)
            q->turn = o->turn;
        if (!others || o->net_turn < in_site)
            in_site = o->net_turn; /* the round that the site is in */
        others = 1;
        if (o->net == q->net && o->net_turn > q->net_turn)
            q->net_turn = o->net_turn;
    }
    if (q->net_turn < in_site)
        q->net_turn = in_site;
    q->turn++;
    q->net_turn++;
    q->next = NULL;
    if (w->work.head == NULL)
        w->work.head = q;
    else
        w->work.tail->next = q;
    w->work.tail = q;
    if (++w->work.waiting <= w->work.max_waiting)
        return;
    /* Full: whoever would be the last to have a turn gives way. */
    for (o = w->work.head; o != NULL; o = o->next)
        if (o->turn > last->turn)
            last = o;
    last = of_the_site(w, last, 1);
    unlink_waiting(w, last);
    answer_busy(last);
}

void web_work_done(web *w, wreq *done)
{
    if (!done->counted)
        return;
    done->counted = 0; /* it may go to a worker once more, by the gate of the passwords (ask_password) */
    w->work.running--;
    while (w->work.head != NULL && w->work.running < w->work.max_running) {
        wreq *q = w->work.head, *o;
        slice m;
        for (o = q->next; o != NULL; o = o->next)
            if (o->turn < q->turn)
                q = o;
        q = of_the_site(w, q, 0);
        unlink_waiting(w, q);
        w->work.turn = q->turn;
        m = http_method(q->r);
        if (http_gone(q->r) && (slice_eq_cstr(m, "GET") || slice_eq_cstr(m, "HEAD"))) {
            http_respond(q->r, 503, NULL, NULL, NULL, 0); /* nobody waits for it */
            wreq_free(q);
            continue;
        }
        run(w, q);
    }
}

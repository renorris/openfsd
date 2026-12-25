/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Server-rendered web UI. Works without JavaScript; the overview map and
 * live table are an optional enhancement (static/live.js).
 */
#include <stdlib.h>
#include <string.h>

#include "crypto/crypto.h"
#include "web/internal.h"

/* Leaflet (overview map) is the only third-party code: allow exactly its
 * files, not all of unpkg.com, so an injection could not load any other
 * package from there. */
#define LEAFLET "https://unpkg.com/leaflet@1.9.4/dist/"
#define HTML_HEADERS                                                                                            \
    "Cache-Control: no-store\r\n" NOSNIFF                                                                       \
    "X-Frame-Options: DENY\r\n"                                                                                 \
    "Referrer-Policy: strict-origin-when-cross-origin\r\n" /* OSM tiles require a referer */                    \
    "Content-Security-Policy: default-src 'self'; script-src 'self' " LEAFLET "leaflet.js; style-src 'self' "   \
    LEAFLET "leaflet.css; img-src 'self' data: https://tile.openstreetmap.org " LEAFLET "images/; "             \
    "connect-src 'self'; object-src 'none'; base-uri 'none'; frame-ancestors 'none'; form-action 'self'\r\n"

#define HSTS "Strict-Transport-Security: max-age=31536000\r\n"

static const char *const rating_names[] = {"Inactive", "Suspended", "OBS", "S1", "S2", "S3", "C1",
                                           "C2",       "C3",        "I1",  "I2", "I3", "SUP", "ADM"};
static const char *const facility_names[] = {"OBS", "FSS", "DEL", "GND", "TWR", "APP", "CTR"};

static const char *rating_name(int r) { return r >= -1 && r <= 12 ? rating_names[r + 1] : "?"; }
static const char *facility_name(int f) { return f >= 0 && f <= 6 ? facility_names[f] : "?"; }

/* ---- layout ---- */

/* The tab's icon, here in the page: without one, browsers ask for /favicon.ico
 * and log that it is missing. */
#define ICON                                                                                                       \
    "data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24'%3E%3Crect width='24' "       \
    "height='24' rx='5' fill='%231f5fbf'/%3E%3Cpath fill='%23fff' transform='translate(2.4 2.4) scale(.8)' "       \
    "d='M12 1.8c.8 0 1.3.9 1.3 2.2v5l7.9 4.6v1.8l-7.9-2.4v5.3l2.5 1.8v1.5L12 20.6l-3.8 1v-1.5l2.5-1.8v-5.3l-7.9 "  \
    "2.4v-1.8l7.9-4.6V4c0-1.3.5-2.2 1.3-2.2z'/%3E%3C/svg%3E"

static void nav_link(buf *b, const char *href, const char *label)
{
    buf_puts(b, "<a href=\"");
    buf_puts(b, href);
    buf_puts(b, "\">");
    buf_puts(b, label);
    buf_puts(b, "</a>");
}

static void csrf_field(buf *b, const viewer *v)
{
    buf_puts(b, "<input type=\"hidden\" name=\"csrf\" value=\"");
    buf_puts(b, v->csrf);
    buf_puts(b, "\">");
}

/* Messages a redirect may carry in ?msg=. Only these are shown, so a link
 * cannot put words of an attacker's choosing on our pages. Add any new
 * message passed to redirect_msg (directly or via q->msg) here. */
static const struct {
    const char *text;
    int refused; /* what was asked for did not happen */
} flashes[] = {
    {"Please sign in.", 0},
    {"Signed in.", 0},
    {"Signed out.", 0},
    {"Disconnected.", 0},
    {"Message sent.", 0},
    {"Broadcast sent.", 0},
    {"Saved.", 0},
    {"User created.", 0},
    {"User deleted.", 0},
    {"Secret rotated. Everyone has been signed out.", 0},
    {"Token revoked.", 0},
    {"Password changed.", 0},
    {"Flight plan saved.", 0},
    {"Flight plan deleted.", 0},
    {"Your session form expired. Please try again.", 1},
    {"That callsign is not online.", 1},
    {"Nothing to send.", 1},
    {"You cannot disconnect a user at or above your rating.", 1},
    {"No such user.", 1},
    {"Tick the confirmation box to delete.", 1},
    {"You cannot delete yourself.", 1},
    {"You cannot delete a user at or above your rating.", 1},
    {"Could not delete the user.", 1},
    {"Tick the confirmation box to rotate.", 1},
    {"Could not rotate the secret.", 1},
    {"No such token.", 1},
    {"Fill in both fields.", 1},
    {"Passwords need 8 to 72 bytes.", 1},
    {"Your current password is wrong.", 1},
    {"Could not save the password.", 1},
    {"No such flight plan.", 1},
};

/* The index of a known message, or -1. */
static int find_flash(const char *m)
{
    size_t i;
    for (i = 0; i < sizeof flashes / sizeof flashes[0]; i++)
        if (strcmp(flashes[i].text, m) == 0)
            return (int)i;
    return -1;
}

static void page_start(wreq *q, const char *title)
{
    buf *b = &q->out;
    settings_data sd;
    char flash[256];
    int fl;
    settings_get(q->w->dep.s, &sd);
    buf_puts(b, "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\">"
                "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
                "<link rel=\"icon\" href=\"" ICON "\"><link rel=\"stylesheet\" href=\"");
    buf_puts(b, asset_url("/static/app.css"));
    buf_puts(b, "\"><title>");
    html_put(b, title);
    buf_puts(b, " · ");
    html_put(b, sd.server_ident);
    buf_puts(b, "</title></head><body><header><a class=\"brand\" href=\"/\">");
    html_put(b, sd.server_ident);
    buf_puts(b, "</a><nav>");
    nav_link(b, "/", "Overview");
    if (viewer_at_least(&q->v, FSD_RATING_SUPERVISOR))
        nav_link(b, "/users", "Users");
    if (viewer_at_least(&q->v, FSD_RATING_ADMINISTRATOR))
        nav_link(b, "/settings", "Settings");
    if (q->v.authed) {
        nav_link(b, "/flightplans", "Flight plans");
        nav_link(b, "/tokens", "API tokens");
        nav_link(b, "/account", "Account");
        buf_puts(b, "<form method=\"post\" action=\"/logout\" class=\"inline\">");
        csrf_field(b, &q->v);
        buf_puts(b, "<button class=\"link\">Sign out (CID ");
        buf_put_i64(b, q->v.u.cid);
        buf_puts(b, ")</button></form>");
    } else {
        nav_link(b, "/login", "Sign in");
    }
    buf_puts(b, "</nav></header><main>");
    if (q->w->dep.fsd_plaintext_public && viewer_at_least(&q->v, FSD_RATING_SUPERVISOR))
        buf_puts(b, "<p class=\"flash error\" id=\"plaintext-fsd\">plaintext FSD is enabled: it is officially "
                    "unsupported, and passwords and traffic are readable on the network</p>");
    if (http_form_get(http_query(q->r), "msg", flash, sizeof flash) == 0 && (fl = find_flash(flash)) >= 0) {
        buf_puts(b, flashes[fl].refused ? "<p class=\"flash error\">" : "<p class=\"flash\">");
        html_put(b, flash);
        buf_puts(b, "</p>");
    }
    if (q->msg[0]) {
        buf_puts(b, "<p class=\"flash error\">");
        html_put(b, q->msg);
        buf_puts(b, "</p>");
    }
}

static void page_end(wreq *q, const char *script)
{
    buf_puts(&q->out, "</main><footer>openfsd ");
    html_put(&q->out, q->w->dep.version);
    buf_puts(&q->out, " &middot; independent software, not affiliated with VATSIM</footer>");
    if (script) {
        buf_puts(&q->out, "<script src=\"");
        buf_puts(&q->out, asset_url(script));
        buf_puts(&q->out, "\" defer></script>");
    }
    buf_puts(&q->out, "</body></html>");
}

static void send_page(wreq *q, int status)
{
    settings_data sd;
    settings_get(q->w->dep.s, &sd);
    /* HSTS only when the operator says the site is served over https. */
    if (strncmp(sd.api_base_url, "https://", 8) == 0)
        http_respond_buf(q->r, status, "text/html; charset=utf-8",
                         status == 429 ? HTML_HEADERS HSTS "Retry-After: 60\r\n" : HTML_HEADERS HSTS, &q->out);
    else
        http_respond_buf(q->r, status, "text/html; charset=utf-8",
                         status == 429 ? HTML_HEADERS "Retry-After: 60\r\n" : HTML_HEADERS, &q->out);
    wreq_free(q);
}

static void redirect_msg(wreq *q, const char *path, const char *msg, const char *extra_headers)
{
    buf loc;
    buf_init(&loc, 1024);
    buf_puts(&loc, path);
    if (msg && msg[0]) {
        buf_puts(&loc, strchr(path, '?') ? "&msg=" : "?msg=");
        url_put(&loc, msg);
    }
    buf_putc(&loc, '\0');
    respond_redirect(q->r, loc.err ? "/" : loc.p, extra_headers);
    buf_free(&loc);
    wreq_free(q);
}

/* Append to q->msg, as far as there is room. */
static void msg_add(wreq *q, const char *s)
{
    size_t have = strlen(q->msg), n = strlen(s), room = sizeof q->msg - 1u - have;
    if (n > room)
        n = room;
    memcpy(q->msg + have, s, n);
    q->msg[have + n] = '\0';
}

/* A page that only says something: q->str the title, q->msg the text, q->cid
 * the status. */
static void note_finish(wreq *q)
{
    char text[sizeof q->msg];
    memcpy(text, q->msg, sizeof text);
    q->msg[0] = '\0'; /* not twice */
    page_start(q, q->str);
    buf_puts(&q->out, "<h1>");
    html_put(&q->out, q->str);
    buf_puts(&q->out, "</h1><p>");
    html_put(&q->out, text);
    buf_puts(&q->out, "</p>");
    page_end(q, NULL);
    send_page(q, q->cid);
}

void pages_note(web *w, http_req *r, int status, const char *title, const char *text)
{
    wreq *q = wreq_new(w, r, NULL, note_finish);
    if (q == NULL)
        return;
    q->cid = status;
    msg_add(q, text);
    memcpy(q->str, title, strlen(title) + 1u); /* a few words of ours */
    wreq_submit(q);
}

/* Gate for pages: redirect anonymous users to /login, others get 403. */
static int gate(wreq *q, int rating)
{
    if (!q->v.authed) {
        redirect_msg(q, "/login", q->msg[0] ? q->msg : "Please sign in.", NULL);
        return 0;
    }
    if (q->v.u.network_rating < rating) {
        page_start(q, "Forbidden");
        buf_puts(&q->out, "<h1>Forbidden</h1><p>Your rating does not allow this page.</p>");
        page_end(q, NULL);
        send_page(q, 403);
        return 0;
    }
    return 1;
}

static void put_rating_select(buf *b, const char *name, int selected, int max)
{
    int r;
    buf_puts(b, "<select name=\"");
    buf_puts(b, name);
    buf_puts(b, "\">");
    for (r = -1; r <= max; r++) {
        buf_puts(b, "<option value=\"");
        buf_put_i64(b, r);
        buf_putc(b, '"');
        if (r == selected)
            buf_puts(b, " selected");
        buf_putc(b, '>');
        buf_puts(b, rating_name(r));
        buf_puts(b, "</option>");
    }
    buf_puts(b, "</select>");
}

/* ---- overview ---- */

typedef struct {
    wreq *q;
    int atc;
    int n;
    int can_kick;
} table_ctx;

static void hex_id(char out[17], unsigned long long id)
{
    int k;
    for (k = 0; k < 16; k++)
        out[k] = "0123456789abcdef"[(id >> (60 - 4 * k)) & 15u];
    out[16] = '\0';
}

static void kick_form(buf *b, const viewer *v, const char *id)
{
    buf_puts(b, "<form method=\"post\" action=\"/online/kick\" class=\"inline\">");
    csrf_field(b, v);
    buf_puts(b, "<input type=\"hidden\" name=\"id\" value=\"");
    buf_puts(b, id);
    buf_puts(b, "\"><input name=\"reason\" placeholder=\"Reason\" size=\"12\">"
                "<button class=\"danger\">Kick</button></form>");
}

static void live_head(buf *b, const char *table, const char *columns, int sup)
{
    buf_puts(b, "<table id=\"");
    buf_puts(b, table);
    buf_puts(b, sup ? "\" class=\"live sup\"><thead><tr>" : "\" class=\"live\"><thead><tr>");
    buf_puts(b, columns);
    buf_puts(b, sup ? "<th class=\"act\"></th></tr></thead><tbody>" : "</tr></thead><tbody>");
}

static void live_empty(buf *b, const char *text, int sup)
{
    buf_puts(b, sup ? "<tr class=\"empty\"><td colspan=\"8\">" : "<tr class=\"empty\"><td colspan=\"7\">");
    buf_puts(b, text);
    buf_puts(b, "</td></tr>");
}

static void row(void *ctx, const fsd_online *o)
{
    table_ctx *t = ctx;
    buf *b = &t->q->out;
    char id[17];
    if (o->is_atc != t->atc)
        return;
    t->n++;
    hex_id(id, o->id);
    buf_puts(b, "<tr data-cs=\"");
    buf_puts(b, id);
    buf_puts(b, "\"><td class=\"cs\">");
    html_put(b, o->callsign);
    if (o->v2)
        buf_puts(b, " <span class=\"muted\" title=\"v2 session\">v2</span>");
    buf_puts(b, "</td><td>");
    html_put(b, o->real_name);
    buf_puts(b, " <span class=\"muted\">");
    buf_put_i64(b, o->cid);
    buf_puts(b, "</span></td><td>");
    buf_puts(b, rating_name(o->rating));
    buf_puts(b, "</td>");
    if (t->atc) {
        buf_puts(b, "<td>");
        html_put(b, o->frequency[0] ? o->frequency : "—");
        buf_puts(b, "</td><td>");
        buf_puts(b, facility_name(o->facility));
        buf_puts(b, "</td><td>");
        buf_put_i64(b, o->vis_range_nm);
        buf_puts(b, " nm</td>");
    } else {
        buf_puts(b, "<td>");
        buf_put_i64(b, o->altitude);
        buf_puts(b, " ft</td><td>");
        buf_put_i64(b, o->groundspeed);
        buf_puts(b, " kt</td><td>");
        html_put(b, o->transponder);
        buf_puts(b, "</td>");
    }
    buf_puts(b, "<td>");
    html_put(b, o->client_name[0] ? o->client_name : "—");
    buf_puts(b, "</td>");
    if (t->can_kick && viewer_can_kick(&t->q->v, o->cid, o->max_rating)) {
        buf_puts(b, "<td class=\"act\">");
        kick_form(b, &t->q->v, id);
        buf_puts(b, "</td>");
    } else if (t->can_kick) {
        buf_puts(b, "<td class=\"act\"></td>");
    }
    buf_puts(b, "</tr>");
}

static void overview_finish(wreq *q)
{
    buf *b = &q->out;
    table_ctx t;
    int sup = viewer_at_least(&q->v, FSD_RATING_SUPERVISOR);
    page_start(q, "Overview");
    buf_puts(b, "<section class=\"stats\"><div><strong id=\"n-total\">");
    buf_put_u64(b, fsd_count(q->w->dep.fsd));
    buf_puts(b, "</strong> online</div><div class=\"muted\"><span id=\"live-state\">Live map and tables update "
                "automatically when JavaScript is on.</span> <a href=\"/\">Refresh</a></div></section>");
    if (q->w->dep.v2 && v2srv_join_link(q->w->dep.v2)[0]) {
        /* the link opens the openfsd client (docs/client.md); openfsdctl reads its text */
        buf_puts(b, "<div class=\"join\"><a class=\"button\" id=\"join\" href=\"");
        html_put(b, v2srv_join_link(q->w->dep.v2));
        buf_puts(b, "\">Join this network</a><p class=\"muted\">Opens in the openfsd client, for pilots and "
                    "controllers. Nothing happens? <a href=\"https://github.com/renorris/openfsd/releases\" "
                    "rel=\"noopener\">Get the openfsd client</a> first, then come back and join.<br>"
                    "Or paste this link there: <code id=\"join-link\">");
        html_put(b, v2srv_join_link(q->w->dep.v2));
        buf_puts(b, "</code></p></div>");
    }
    buf_puts(b, "<div id=\"map\" class=\"map\" hidden></div>");
    if (sup) {
        buf_puts(b, "<details class=\"panel\"><summary>Send a server message</summary>"
                    "<form method=\"post\" action=\"/online/broadcast\" class=\"row\">");
        csrf_field(b, &q->v);
        buf_puts(b, "<input name=\"text\" placeholder=\"Message to everyone online\" required maxlength=\"400\">"
                    "<button>Broadcast</button></form>"
                    "<form method=\"post\" action=\"/online/message\" class=\"row\">");
        csrf_field(b, &q->v);
        buf_puts(b, "<input name=\"callsign\" placeholder=\"Callsign\" required size=\"10\">"
                    "<input name=\"text\" placeholder=\"Message\" required maxlength=\"400\">"
                    "<button>Send</button></form></details>");
    }
    memset(&t, 0, sizeof t);
    t.q = q;
    t.can_kick = sup;
    if (sup) {
        /* for the rows live.js adds (viewer_can_kick, as far as it can tell) */
        buf_puts(b, "<template id=\"kick\" data-cid=\"");
        buf_put_i64(b, q->v.u.cid);
        buf_puts(b, "\" data-rating=\"");
        buf_put_i64(b, q->v.u.network_rating);
        buf_puts(b, "\">");
        kick_form(b, &q->v, "");
        buf_puts(b, "</template>");
    }
    buf_puts(b, "<h2>Controllers</h2>");
    live_head(b, "atc", "<th>Callsign</th><th>Name</th><th>Rating</th><th>Frequency</th><th>Facility</th>"
                        "<th>Range</th><th>Client</th>", sup);
    t.atc = 1;
    fsd_each_online(q->w->dep.fsd, row, &t);
    if (t.n == 0)
        live_empty(b, "No controllers online.", sup);
    buf_puts(b, "</tbody></table><h2>Pilots</h2>");
    live_head(b, "pilots", "<th>Callsign</th><th>Name</th><th>Rating</th><th>Altitude</th><th>Speed</th>"
                           "<th>Squawk</th><th>Client</th>", sup);
    t.atc = 0;
    t.n = 0;
    fsd_each_online(q->w->dep.fsd, row, &t);
    if (t.n == 0)
        live_empty(b, "No pilots online.", sup);
    buf_puts(b, "</tbody></table>");
    page_end(q, "/static/live.js");
    send_page(q, 200);
}

/* ---- online actions ---- */

/* A callsign as people type it: with blanks around it, in small letters. The
 * hex digits of a session id read the same either way. */
static void trim_upper(char *s)
{
    size_t n = strlen(s), i, skip = 0;
    while (n > 0 && s[n - 1u] == ' ')
        n--;
    while (skip < n && s[skip] == ' ')
        skip++;
    for (i = skip; i < n; i++)
        s[i - skip] = s[i] >= 'a' && s[i] <= 'z' ? (char)(s[i] - 'a' + 'A') : s[i];
    s[n - skip] = '\0';
}

static void online_action_work(wreq *q)
{
    if (!q->v.authed || q->v.u.network_rating < FSD_RATING_SUPERVISOR)
        return;
    if (target_read(q->r, q->str2, sizeof q->str2) != 0)
        q->str2[0] = '\0';
    trim_upper(q->str2);
    if (http_form_get(http_body(q->r), "text", q->str, sizeof q->str) != 0)
        http_form_get(http_body(q->r), "reason", q->str, sizeof q->str);
    q->status = 1;
}

static void online_action_finish(wreq *q)
{
    slice p = http_path(q->r);
    const char *msg;
    fsd_online o;
    if (q->status != 1) {
        if (!gate(q, FSD_RATING_SUPERVISOR))
            return;
    }
    if (slice_eq_cstr(p, "/online/kick") && target_find(q->w, q->str2, &o) == 0 &&
        !viewer_can_kick(&q->v, o.cid, o.max_rating))
        msg = "You cannot disconnect a user at or above your rating.";
    else if (slice_eq_cstr(p, "/online/kick"))
        msg = target_kick(q->w, q->str2, q->str[0] ? q->str : "Disconnected by a supervisor") == 0
                  ? "Disconnected."
                  : "That callsign is not online.";
    else if (slice_eq_cstr(p, "/online/message"))
        msg = !q->str[0] ? "Nothing to send."
              : target_message(q->w, q->str2, q->str) == 0 ? "Message sent."
                                                           : "That callsign is not online.";
    else {
        if (q->str[0])
            fsd_broadcast(q->w->dep.fsd, q->str);
        msg = q->str[0] ? "Broadcast sent." : "Nothing to send.";
    }
    redirect_msg(q, "/", msg, NULL);
}

/* ---- login / logout ---- */

static void login_form(wreq *q, int status)
{
    buf *b = &q->out;
    page_start(q, "Sign in");
    buf_puts(b, "<h1>Sign in</h1><form method=\"post\" action=\"/login\" class=\"card\">"
                "<label>CID <input name=\"cid\" inputmode=\"numeric\" autocomplete=\"username\" required></label>"
                "<label>Password <input name=\"password\" type=\"password\" autocomplete=\"current-password\" "
                "required></label><button>Sign in</button></form>");
    page_end(q, NULL);
    send_page(q, status);
}

static void login_get_finish(wreq *q)
{
    if (q->v.authed) {
        redirect_msg(q, "/", NULL, NULL);
        return;
    }
    login_form(q, 200);
}

static void login_post_work(wreq *q)
{
    char cid_s[32], pw[256], sid[48];
    unsigned char raw[32], csrf[32], h[32];
    int cid;
    q->status = 0;
    if (http_form_get(http_body(q->r), "cid", cid_s, sizeof cid_s) != 0 ||
        http_form_get(http_body(q->r), "password", pw, sizeof pw) != 0 ||
        slice_to_int(slice_cstr(cid_s), 1, 2147483647, &cid) != 0 ||
        auth_check_password(q->w->dep.a, cid, slice_cstr(pw), &q->user) != 0 ||
        q->user.network_rating < FSD_RATING_OBSERVER) {
        memcpy(q->msg, "Wrong CID or password.", 23);
        return;
    }
    if (crypto_random(raw, 32) != 0 || crypto_random(csrf, 32) != 0)
        return;
    sha256(raw, 32, h);
    if (store_session_create(q->w->dep.d, h, cid, csrf, now_unix() + SESSION_TTL) != 0)
        return;
    store_session_purge(q->w->dep.d, now_unix());
    sid[base64_encode(raw, 32, sid, 1)] = '\0';
    memcpy(q->str2, sid, strlen(sid) + 1);
    q->status = 1;
}

static void login_post_finish(wreq *q)
{
    buf h;
    settings_data sd;
    if (q->status != 1) {
        if (!q->msg[0])
            memcpy(q->msg, "Sign-in failed. Try again.", 27);
        q->v.authed = 0;
        login_form(q, 401);
        return;
    }
    settings_get(q->w->dep.s, &sd);
    buf_init(&h, 512);
    buf_puts(&h, "Set-Cookie: " SESSION_COOKIE "=");
    buf_puts(&h, q->str2);
    buf_puts(&h, "; Path=/; HttpOnly; SameSite=Lax; Max-Age=");
    buf_put_i64(&h, SESSION_TTL);
    if (strncmp(sd.api_base_url, "https://", 8) == 0 || slice_eq_cstr(http_header(q->r, "X-Forwarded-Proto"), "https"))
        buf_puts(&h, "; Secure");
    buf_puts(&h, "\r\n");
    buf_putc(&h, '\0');
    redirect_msg(q, "/", "Signed in.", h.p);
    buf_free(&h);
}

static void logout_work(wreq *q)
{
    /* authed is cleared when the CSRF field is missing or wrong. */
    if (q->v.via_session && q->v.authed)
        store_session_delete(q->w->dep.d, q->v.sid_hash);
}

static void logout_finish(wreq *q)
{
    /* A valid session with a missing or wrong CSRF token (a cross-site post)
     * keeps its cookie too. */
    if (q->v.via_session && !q->v.authed) {
        redirect_msg(q, "/", q->msg, NULL);
        return;
    }
    redirect_msg(q, "/", "Signed out.", "Set-Cookie: " SESSION_COOKIE "=; Path=/; HttpOnly; SameSite=Lax; Max-Age=0\r\n");
}

/* ---- users ---- */

static void users_work(wreq *q)
{
    char query[128] = "", page_s[16] = "";
    if (!viewer_at_least(&q->v, FSD_RATING_SUPERVISOR))
        return;
    http_form_get(http_query(q->r), "q", query, sizeof query);
    memcpy(q->str2, query, strlen(query) + 1);
    q->page = 1;
    if (http_form_get(http_query(q->r), "page", page_s, sizeof page_s) == 0)
        slice_to_int(slice_cstr(page_s), 1, 1000000, &q->page);
    q->rc = store_user_list(q->w->dep.d, query, (q->page - 1) * LIST_PAGE, q->users, LIST_PAGE, &q->n, &q->total);
}

static void page_link(buf *b, const char *query, int page, const char *label)
{
    buf_puts(b, "<a href=\"/users?q=");
    {
        buf tmp;
        buf_init(&tmp, 512);
        url_put(&tmp, query);
        buf_putc(&tmp, '\0');
        html_put(b, tmp.p);
        buf_free(&tmp);
    }
    buf_puts(b, "&amp;page=");
    buf_put_i64(b, page);
    buf_puts(b, "\">");
    buf_puts(b, label);
    buf_puts(b, "</a>");
}

static void users_finish(wreq *q)
{
    buf *b = &q->out;
    int i, pages;
    if (!gate(q, FSD_RATING_SUPERVISOR))
        return;
    page_start(q, "Users");
    buf_puts(b, "<h1>Users</h1><form method=\"get\" action=\"/users\" class=\"row\">"
                "<input name=\"q\" placeholder=\"CID, name or email\" value=\"");
    html_put(b, q->str2);
    buf_puts(b, "\"><button>Search</button><a class=\"button\" href=\"/users/new\">New user</a></form>");
    buf_puts(b, "<table class=\"users\"><thead><tr><th>CID</th><th>Name</th><th>Email</th><th>Rating</th>"
                "<th class=\"act\"></th></tr></thead><tbody>");
    for (i = 0; i < q->n; i++) {
        store_user *u = &q->users[i];
        buf_puts(b, "<tr><td>");
        buf_put_i64(b, u->cid);
        buf_puts(b, "</td><td>");
        html_put(b, u->first_name);
        buf_putc(b, ' ');
        html_put(b, u->last_name);
        buf_puts(b, "</td><td>");
        html_put(b, u->email);
        buf_puts(b, "</td><td>");
        buf_puts(b, rating_name(u->network_rating));
        buf_puts(b, "</td><td class=\"act\"><a href=\"/users/");
        buf_put_i64(b, u->cid);
        buf_puts(b, viewer_can_manage(&q->v, u) ? "\">Edit</a></td></tr>" : "\">View</a></td></tr>");
    }
    if (q->n == 0)
        buf_puts(b, "<tr class=\"empty\"><td colspan=\"5\">No users found.</td></tr>");
    buf_puts(b, "</tbody></table><p class=\"muted\">");
    buf_put_i64(b, q->total);
    buf_puts(b, " users. ");
    pages = (q->total + LIST_PAGE - 1) / LIST_PAGE;
    if (q->page > 1)
        page_link(b, q->str2, q->page - 1, "← Previous");
    if (q->page < pages) {
        buf_putc(b, ' ');
        page_link(b, q->str2, q->page + 1, "Next →");
    }
    buf_puts(b, "</p>");
    page_end(q, NULL);
    send_page(q, 200);
}

/* Someone the viewer may look up but not change. */
static void user_view(wreq *q, const store_user *u)
{
    buf *b = &q->out;
    page_start(q, "User");
    buf_puts(b, "<h1>User ");
    buf_put_i64(b, u->cid);
    buf_puts(b, "</h1><dl class=\"card\"><dt>Name</dt><dd>");
    html_put(b, u->first_name);
    buf_putc(b, ' ');
    html_put(b, u->last_name);
    buf_puts(b, "</dd><dt>Email</dt><dd>");
    html_put(b, u->email[0] ? u->email : "—");
    buf_puts(b, "</dd><dt>Network rating</dt><dd>");
    buf_puts(b, rating_name(u->network_rating));
    buf_puts(b, "</dd></dl><p class=\"muted\">You can only change users below your own rating.</p>");
    page_end(q, NULL);
}

static void user_form(wreq *q, const store_user *u, int is_new)
{
    buf *b = &q->out;
    page_start(q, is_new ? "New user" : "Edit user");
    if (is_new) {
        buf_puts(b, "<h1>New user</h1><form method=\"post\" action=\"/users/new\" class=\"card\">");
    } else {
        buf_puts(b, "<h1>User ");
        buf_put_i64(b, u->cid);
        buf_puts(b, "</h1><form method=\"post\" action=\"/users/");
        buf_put_i64(b, u->cid);
        buf_puts(b, "\" class=\"card\">");
    }
    csrf_field(b, &q->v);
    buf_puts(b, "<label>First name <input name=\"first_name\" maxlength=\"63\" value=\"");
    html_put(b, u->first_name);
    buf_puts(b, "\"></label><label>Last name <input name=\"last_name\" maxlength=\"63\" value=\"");
    html_put(b, u->last_name);
    buf_puts(b, "\"></label><label>Email <input name=\"email\" type=\"email\" maxlength=\"127\" value=\"");
    html_put(b, u->email);
    buf_puts(b, "\"></label><label>Network rating ");
    put_rating_select(b, "network_rating", u->network_rating, q->v.u.network_rating);
    buf_puts(b, "</label><label>Pilot rating <input name=\"pilot_rating\" inputmode=\"numeric\" value=\"");
    buf_put_i64(b, u->pilot_rating);
    buf_puts(b, "\"></label>");
    if (!is_new && u->cid == q->v.u.cid) {
        buf_puts(b, "<p class=\"muted\">Change your own password on the <a href=\"/account\">Account</a> page.</p>");
    } else {
        buf_puts(b, "<label>");
        buf_puts(b, is_new ? "Password" : "New password (leave empty to keep)");
        buf_puts(b, " <input name=\"password\" type=\"password\" autocomplete=\"new-password\" minlength=\"8\" maxlength=\"72\"");
        if (is_new)
            buf_puts(b, " required");
        buf_puts(b, "></label>");
    }
    buf_puts(b, "<button>");
    buf_puts(b, is_new ? "Create user" : "Save changes");
    buf_puts(b, "</button></form>");
    if (!is_new) {
        buf_puts(b, "<form method=\"post\" action=\"/users/");
        buf_put_i64(b, u->cid);
        buf_puts(b, "/delete\" class=\"card danger-zone\">");
        csrf_field(b, &q->v);
        buf_puts(b, "<p>Deleting a user disconnects them and cannot be undone.</p>"
                    "<label><input type=\"checkbox\" name=\"confirm\" value=\"yes\" required> I am sure</label>"
                    "<button class=\"danger\">Delete user</button></form>");
    }
    page_end(q, NULL);
}

static void user_get_work(wreq *q)
{
    if (!viewer_at_least(&q->v, FSD_RATING_SUPERVISOR))
        return;
    q->rc = q->cid ? store_user_get(q->w->dep.d, q->cid, &q->user) : 0;
    if (!q->cid) {
        memset(&q->user, 0, sizeof q->user);
        q->user.network_rating = FSD_RATING_OBSERVER;
    }
}

static void user_get_finish(wreq *q)
{
    if (!gate(q, FSD_RATING_SUPERVISOR))
        return;
    if (q->rc != 0) {
        redirect_msg(q, "/users", "No such user.", NULL);
        return;
    }
    if (q->cid != 0 && !viewer_can_manage(&q->v, &q->user))
        user_view(q, &q->user);
    else
        user_form(q, &q->user, q->cid == 0);
    send_page(q, 200);
}

/* Read the user form into u; returns 0 or sets q->msg. */
static int read_user_form(wreq *q, store_user *u, int is_new, int *pw_changed)
{
    slice body = http_body(q->r);
    char pw[256] = "", num[16];
    int rating;
    *pw_changed = 0;
    http_form_get(body, "first_name", u->first_name, sizeof u->first_name);
    http_form_get(body, "last_name", u->last_name, sizeof u->last_name);
    http_form_get(body, "email", u->email, sizeof u->email);
    if (http_form_get(body, "network_rating", num, sizeof num) != 0 ||
        slice_to_int(slice_cstr(num), -1, 12, &rating) != 0) {
        memcpy(q->msg, "Pick a network rating.", 23);
        return -1;
    }
    if (rating > q->v.u.network_rating) {
        memcpy(q->msg, "You cannot grant a rating above your own.", 42);
        return -1;
    }
    u->network_rating = rating;
    if (http_form_get(body, "pilot_rating", num, sizeof num) == 0 && num[0])
        slice_to_int(slice_cstr(num), 0, 255, &u->pilot_rating);
    http_form_get(body, "password", pw, sizeof pw);
    if (pw[0] && !is_new && u->cid == q->v.u.cid) {
        /* The Account page asks for the current password; a stolen session
         * must not be able to skip that here. */
        memcpy(q->msg, "Change your own password on the Account page.", 46);
        return -1;
    }
    if (pw[0] || is_new) {
        if (password_problem(pw) != NULL) {
            memcpy(q->msg, "Passwords need 8 to 72 bytes.", 30);
            return -1;
        }
        if (auth_hash_password(slice_cstr(pw), u->password_hash) != 0) {
            memcpy(q->msg, "Could not hash the password.", 29);
            return -1;
        }
        *pw_changed = 1;
    }
    return 0;
}

static void user_post_work(wreq *q)
{
    int pw_changed, old_rating;
    if (!viewer_at_least(&q->v, FSD_RATING_SUPERVISOR))
        return;
    q->status = 0;
    if (q->cid == 0) {
        memset(&q->user, 0, sizeof q->user);
        if (read_user_form(q, &q->user, 1, &pw_changed) != 0)
            return;
        if (store_user_create(q->w->dep.d, &q->user) != 0) {
            memcpy(q->msg, "Could not create the user.", 27);
            return;
        }
        q->status = 1;
        return;
    }
    if (store_user_get(q->w->dep.d, q->cid, &q->user) != 0) {
        memcpy(q->msg, "No such user.", 14);
        return;
    }
    if (!viewer_can_manage(&q->v, &q->user)) {
        memcpy(q->msg, "You cannot edit a user at or above your rating.", 48);
        q->status = 2;
        return;
    }
    old_rating = q->user.network_rating;
    if (read_user_form(q, &q->user, 0, &pw_changed) != 0)
        return;
    if (pw_changed || q->user.network_rating < old_rating)
        q->user.token_epoch++; /* invalidates the user's JWTs */
    if (store_user_update(q->w->dep.d, &q->user) != 0) {
        memcpy(q->msg, "Could not save the user.", 25);
        return;
    }
    if (pw_changed || q->user.network_rating < old_rating) {
        /* Keep the editor's own session when they edit themselves. */
        auth_revoke_sessions(q->w->dep.a, q->user.cid,
                             q->user.cid == q->v.u.cid && q->v.via_session ? q->v.sid_hash : NULL, pw_changed);
        q->disconnect_cid = q->user.cid;
    }
    q->status = 1;
}

static void user_post_finish(wreq *q)
{
    buf loc;
    if (!gate(q, FSD_RATING_SUPERVISOR))
        return;
    if (q->cid != 0 && q->user.cid == 0) {
        redirect_msg(q, "/users", "No such user.", NULL);
        return;
    }
    if (q->status != 1) {
        if (q->status == 2)
            user_view(q, &q->user);
        else
            user_form(q, &q->user, q->cid == 0);
        send_page(q, 400);
        return;
    }
    if (q->disconnect_cid)
        fsd_disconnect_cid(q->w->dep.fsd, q->disconnect_cid, "Your account was changed by a supervisor");
    buf_init(&loc, 64);
    buf_puts(&loc, "/users/");
    buf_put_i64(&loc, q->user.cid);
    buf_putc(&loc, '\0');
    redirect_msg(q, loc.p, q->cid ? "Saved." : "User created.", NULL);
    buf_free(&loc);
}

static void user_delete_work(wreq *q)
{
    char confirm[8];
    if (!viewer_at_least(&q->v, FSD_RATING_SUPERVISOR))
        return;
    q->status = 0;
    if (http_form_get(http_body(q->r), "confirm", confirm, sizeof confirm) != 0 || strcmp(confirm, "yes") != 0)
        memcpy(q->msg, "Tick the confirmation box to delete.", 37);
    else if (q->cid == q->v.u.cid)
        memcpy(q->msg, "You cannot delete yourself.", 28);
    else if (store_user_get(q->w->dep.d, q->cid, &q->user) != 0)
        memcpy(q->msg, "No such user.", 14);
    else if (!viewer_can_manage(&q->v, &q->user))
        memcpy(q->msg, "You cannot delete a user at or above your rating.", 50);
    else if (store_user_delete(q->w->dep.d, q->cid) != 0)
        memcpy(q->msg, "Could not delete the user.", 27);
    else
        q->status = 1;
}

static void user_delete_finish(wreq *q)
{
    if (!gate(q, FSD_RATING_SUPERVISOR))
        return;
    if (q->status == 1) {
        fsd_disconnect_cid(q->w->dep.fsd, q->cid, "Account deleted");
        redirect_msg(q, "/users", "User deleted.", NULL);
    } else {
        redirect_msg(q, "/users", q->msg, NULL);
    }
}

/* ---- settings ---- */

/* wrong: what to say of a value that setting_allowed refuses. */
static const struct {
    const char *key, *label, *help, *wrong;
} setting_fields[] = {
    {SETTINGS_KEY_IDENT, "Server name", "Shown in the server list, the datafeed and the openfsd client.",
     "must not be empty or contain a colon"},
    {SETTINGS_KEY_HOSTNAME, "Public hostname or IP", "What clients connect to.",
     "needs only the name or address, like fsd.example.org: no https://, no port, no spaces"},
    {SETTINGS_KEY_LOCATION, "Location", "Shown in the server list.", "must not contain a colon"},
    {SETTINGS_KEY_BASE_URL, "Public web URL", "e.g. https://fsd.example.org. Empty: taken from each request.",
     "needs an address that starts with https:// or http://, or nothing"},
    {SETTINGS_KEY_WELCOME, "Welcome message", "Sent to every client at login, one line per row. Blank rows are left out.",
     "contains characters that are not allowed"},
};
#define N_SETTING_FIELDS (sizeof setting_fields / sizeof setting_fields[0])

/* What was typed, to show it again if something is wrong with it. Room for
 * more than a setting holds, or what is too long would look like left out. */
typedef struct {
    int have[N_SETTING_FIELDS];
    char v[N_SETTING_FIELDS][8192];
} settings_form;

static void settings_render(wreq *q, const settings_form *sf)
{
    buf *b = &q->out;
    settings_data sd;
    size_t i;
    settings_get(q->w->dep.s, &sd);
    page_start(q, "Settings");
    buf_puts(b, "<h1>Settings</h1><form method=\"post\" action=\"/settings\" class=\"card\">");
    csrf_field(b, &q->v);
    for (i = 0; i < N_SETTING_FIELDS; i++) {
        const char *key = setting_fields[i].key;
        size_t cap = 0;
        const char *v = settings_field(&sd, key, &cap);
        int area = strcmp(key, SETTINGS_KEY_WELCOME) == 0;
        if (sf != NULL && sf->have[i])
            v = sf->v[i];
        buf_puts(b, "<label>");
        buf_puts(b, setting_fields[i].label);
        buf_puts(b, area ? " <textarea rows=\"4\" name=\"" : " <input name=\"");
        buf_puts(b, key);
        buf_puts(b, "\" maxlength=\"");
        buf_put_u64(b, cap - 1u);
        buf_puts(b, area ? "\">" : "\" value=\"");
        html_put(b, v);
        buf_puts(b, area ? "</textarea><small>" : "\"><small>");
        buf_puts(b, setting_fields[i].help);
        buf_puts(b, "</small></label>");
    }
    buf_puts(b, "<button>Save</button></form><form method=\"post\" action=\"/settings/rotate\" class=\"card "
                "danger-zone\">");
    csrf_field(b, &q->v);
    buf_puts(b, "<p>Rotating the signing secret signs everyone out and invalidates every login token. "
                "Opaque API tokens keep working.</p><label><input type=\"checkbox\" name=\"confirm\" value=\"yes\" "
                "required> I am sure</label><button class=\"danger\">Rotate secret</button></form>");
    page_end(q, NULL);
}

static void settings_finish(wreq *q)
{
    if (!gate(q, FSD_RATING_ADMINISTRATOR))
        return;
    settings_render(q, NULL);
    send_page(q, 200);
}

/* All of it is stored, or none. */
static void settings_post_work(wreq *q)
{
    settings_form *sf;
    settings_data sd;
    size_t i;
    if (!viewer_at_least(&q->v, FSD_RATING_ADMINISTRATOR) || (sf = calloc(1, sizeof *sf)) == NULL)
        return;
    q->extra = sf;
    settings_get(q->w->dep.s, &sd);
    for (i = 0; i < N_SETTING_FIELDS; i++) {
        const char *key = setting_fields[i].key, *why = NULL;
        char *v = sf->v[i], *r, *d;
        size_t cap = 0;
        if (http_form_get(http_body(q->r), key, v, sizeof sf->v[i]) != 0)
            continue;
        sf->have[i] = 1;
        /* Browsers send CRLF in textareas; FSD welcome lines split on LF. */
        for (r = d = v; *r; r++)
            if (*r != '\r')
                *d++ = *r;
        *d = '\0';
        (void)settings_field(&sd, key, &cap);
        if (strlen(v) >= cap)
            why = "is too long";
        else if (setting_allowed(key, v) != 0 ||
                 (v[strspn(v, " ")] == '\0' &&
                  (strcmp(key, SETTINGS_KEY_IDENT) == 0 || strcmp(key, SETTINGS_KEY_HOSTNAME) == 0)))
            why = setting_fields[i].wrong;
        if (why != NULL && q->msg[0] == '\0') {
            msg_add(q, "Nothing was saved: ");
            msg_add(q, setting_fields[i].label);
            msg_add(q, " ");
            msg_add(q, why);
            msg_add(q, ".");
        }
    }
    if (q->msg[0])
        return;
    for (i = 0; i < N_SETTING_FIELDS; i++) {
        if (sf->have[i] && settings_set(q->w->dep.s, setting_fields[i].key, sf->v[i]) != 0) {
            msg_add(q, "Could not save this: ");
            msg_add(q, setting_fields[i].label);
            msg_add(q, ".");
            return;
        }
    }
    q->status = 1;
}

static void settings_rotate_work(wreq *q)
{
    char confirm[8];
    if (!viewer_at_least(&q->v, FSD_RATING_ADMINISTRATOR))
        return;
    if (http_form_get(http_body(q->r), "confirm", confirm, sizeof confirm) != 0 || strcmp(confirm, "yes") != 0) {
        memcpy(q->msg, "Tick the confirmation box to rotate.", 37);
        return;
    }
    if (settings_rotate_secret(q->w->dep.s) == 0) {
        store_session_purge(q->w->dep.d, 1LL << 62);
        q->status = 1;
    } else {
        memcpy(q->msg, "Could not rotate the secret.", 29);
    }
}

static void settings_post_finish(wreq *q)
{
    if (!gate(q, FSD_RATING_ADMINISTRATOR))
        return;
    if (slice_eq_cstr(http_path(q->r), "/settings/rotate")) {
        redirect_msg(q, q->status == 1 ? "/login" : "/settings",
                     q->status == 1 ? "Secret rotated. Everyone has been signed out." : q->msg, NULL);
    } else if (q->status == 1) {
        redirect_msg(q, "/settings", "Saved.", NULL);
    } else {
        settings_render(q, q->extra);
        send_page(q, 400);
    }
}

/* ---- API tokens ---- */

static void tokens_work(wreq *q)
{
    if (!q->v.authed)
        return;
    q->rc = store_token_list(q->w->dep.d, q->v.u.cid, q->toks, MAX_TOKENS, &q->n);
}

static void tokens_render(wreq *q, const char *new_token)
{
    buf *b = &q->out;
    int i;
    page_start(q, "API tokens");
    buf_puts(b, "<h1>API tokens</h1><p class=\"muted\">Tokens act as you in the JSON API "
                "(<code>Authorization: Bearer …</code>). Revoke any you no longer use.</p>");
    if (new_token) {
        buf_puts(b, "<div class=\"card\"><p>Copy this token now; it is not shown again.</p><code class=\"token\">");
        html_put(b, new_token);
        buf_puts(b, "</code></div>");
    }
    buf_puts(b, "<table class=\"tokens\"><thead><tr><th>Name</th><th>Created</th><th>Expires</th>"
                "<th>Last used</th><th class=\"act\"></th></tr>"
                "</thead><tbody>");
    for (i = 0; i < q->n; i++) {
        store_token *t = &q->toks[i];
        buf_puts(b, "<tr><td>");
        html_put(b, t->name);
        buf_puts(b, "</td><td>");
        put_rfc3339(b, t->created_at);
        buf_puts(b, "</td><td>");
        if (t->expires_at)
            put_rfc3339(b, t->expires_at);
        else
            buf_puts(b, "never");
        buf_puts(b, "</td><td>");
        if (t->last_used_at)
            put_rfc3339(b, t->last_used_at);
        else
            buf_puts(b, "never");
        buf_puts(b, "</td><td class=\"act\"><form method=\"post\" class=\"inline\" action=\"/tokens/");
        buf_put_i64(b, t->id);
        buf_puts(b, "/delete\">");
        csrf_field(b, &q->v);
        buf_puts(b, "<button class=\"danger\">Revoke</button></form></td></tr>");
    }
    if (q->n == 0)
        buf_puts(b, "<tr class=\"empty\"><td colspan=\"5\">No tokens.</td></tr>");
    buf_puts(b, "</tbody></table><form method=\"post\" action=\"/tokens\" class=\"card row\">");
    csrf_field(b, &q->v);
    buf_puts(b, "<input name=\"name\" placeholder=\"Token name\" required maxlength=\"60\">"
                "<input name=\"days\" placeholder=\"Expires in days (empty: never)\" inputmode=\"numeric\">"
                "<button>Create token</button></form>");
    page_end(q, NULL);
}

static void tokens_finish(wreq *q)
{
    if (!gate(q, FSD_RATING_INACTIVE))
        return;
    tokens_render(q, NULL);
    send_page(q, 200);
}

static void tokens_post_work(wreq *q)
{
    char name[STORE_NAME_MAX], days_s[16] = "";
    int days = 0;
    if (!q->v.authed)
        return;
    if (http_form_get(http_body(q->r), "name", name, sizeof name) != 0 || name[0] == '\0') {
        memcpy(q->msg, "Give the token a name.", 23);
    } else if (store_token_count(q->w->dep.d, q->v.u.cid, &q->n) != 0 || q->n >= MAX_TOKENS_PER_USER) {
        memcpy(q->msg, "Token limit reached. Delete an unused token first.", 51);
    } else {
        http_form_get(http_body(q->r), "days", days_s, sizeof days_s);
        if (days_s[0] && slice_to_int(slice_cstr(days_s), 1, 3650, &days) != 0) {
            memcpy(q->msg, "Expiry must be 1 to 3650 days.", 31);
        } else if (auth_api_token_create(q->w->dep.a, q->v.u.cid, name, days ? now_unix() + days * 86400LL : 0,
                                         q->str2, &q->id) == 0) {
            q->status = 1;
        }
    }
    q->rc = store_token_list(q->w->dep.d, q->v.u.cid, q->toks, MAX_TOKENS, &q->n);
}

static void tokens_post_finish(wreq *q)
{
    if (!gate(q, FSD_RATING_INACTIVE))
        return;
    /* Render directly (no redirect) so the new token is shown once. */
    tokens_render(q, q->status == 1 ? q->str2 : NULL);
    send_page(q, q->status == 1 ? 201 : 400);
}

static void token_delete_work(wreq *q)
{
    if (q->v.authed)
        q->status = store_token_delete(q->w->dep.d, q->cid, q->v.u.cid) == 0;
}

static void token_delete_finish(wreq *q)
{
    if (!gate(q, FSD_RATING_INACTIVE))
        return;
    redirect_msg(q, "/tokens", q->status ? "Token revoked." : "No such token.", NULL);
}

/* ---- account ---- */

static void account_finish(wreq *q)
{
    buf *b = &q->out;
    if (!gate(q, FSD_RATING_INACTIVE))
        return;
    page_start(q, "Account");
    buf_puts(b, "<h1>");
    html_put(b, q->v.u.first_name);
    buf_putc(b, ' ');
    html_put(b, q->v.u.last_name);
    buf_puts(b, "</h1><dl class=\"card\"><dt>CID</dt><dd>");
    buf_put_i64(b, q->v.u.cid);
    buf_puts(b, "</dd><dt>Network rating</dt><dd>");
    buf_puts(b, rating_name(q->v.u.network_rating));
    buf_puts(b, "</dd><dt>Email</dt><dd>");
    html_put(b, q->v.u.email[0] ? q->v.u.email : "—");
    buf_puts(b, "</dd></dl><form method=\"post\" action=\"/account/password\" class=\"card\"><h2>Change password</h2>");
    csrf_field(b, &q->v);
    buf_puts(b, "<label>Current password <input name=\"current\" type=\"password\" autocomplete=\"current-password\" "
                "required></label><label>New password <input name=\"password\" type=\"password\" "
                "autocomplete=\"new-password\" minlength=\"8\" maxlength=\"72\" required></label><button>Change password</button>"
                "</form>");
    page_end(q, NULL);
    send_page(q, 200);
}

static void password_work(wreq *q)
{
    char cur[256], pw[256];
    store_user u;
    if (!q->v.authed)
        return;
    if (http_form_get(http_body(q->r), "current", cur, sizeof cur) != 0 ||
        http_form_get(http_body(q->r), "password", pw, sizeof pw) != 0) {
        memcpy(q->msg, "Fill in both fields.", 21);
    } else if (password_problem(pw) != NULL) {
        memcpy(q->msg, "Passwords need 8 to 72 bytes.", 30);
    } else if (auth_check_password(q->w->dep.a, q->v.u.cid, slice_cstr(cur), &u) != 0) {
        memcpy(q->msg, "Your current password is wrong.", 32);
    } else if (auth_hash_password(slice_cstr(pw), u.password_hash) != 0) {
        memcpy(q->msg, "Could not save the password.", 29);
    } else if (u.token_epoch++, store_user_update(q->w->dep.d, &u) != 0) {
        memcpy(q->msg, "Could not save the password.", 29);
    } else {
        /* Sign out everywhere else; API tokens go too. */
        auth_revoke_sessions(q->w->dep.a, u.cid, q->v.via_session ? q->v.sid_hash : NULL, 1);
        q->status = 1;
    }
}

static void password_finish(wreq *q)
{
    if (!gate(q, FSD_RATING_INACTIVE))
        return;
    if (q->status == 1)
        fsd_disconnect_cid(q->w->dep.fsd, q->v.u.cid, "Password changed");
    redirect_msg(q, "/account", q->status == 1 ? "Password changed." : q->msg, NULL);
}

/* ---- flight plans (own, prefiled) ---- */

static const char *const plan_labels[WEB_PLAN_FIELDS] = {
    "Rules (I/V)", "Aircraft", "Cruise TAS", "Departure", "Departure time (UTC)", "Actual departure",
    "Altitude", "Arrival", "Enroute hours", "Enroute minutes", "Fuel hours", "Fuel minutes",
    "Alternate", "Remarks", "Route"};

static void plans_work(wreq *q)
{
    if (q->v.authed && q->w->dep.fp_relink_s > 0)
        q->rc = web_plans_load(q);
}

static void plans_render(wreq *q, const char *const form[WEB_PLAN_FIELDS + 1])
{
    buf *b = &q->out;
    int i, k;
    page_start(q, "Flight plans");
    buf_puts(b, "<h1>Flight plans</h1>");
    if (q->w->dep.fp_relink_s <= 0) {
        buf_puts(b, "<p class=\"muted\">Flight plans are kept by the core server; prefile there.</p>");
        page_end(q, NULL);
        return;
    }
    buf_puts(b, "<p class=\"muted\">A plan filed here, or from a client, is attached when you connect with its "
                "callsign within ");
    buf_put_i64(b, q->w->dep.fp_relink_s / 3600);
    buf_puts(b, " h of its last use, and controllers see it as filed.</p>"
                "<table class=\"plans\"><thead><tr><th>Callsign</th><th>Route</th><th>Updated</th>"
                "<th>Relinks until</th><th class=\"act\"></th>"
                "</tr></thead><tbody>");
    for (i = 0; i < q->n; i++) {
        store_flightplan *fp = &q->fps[i];
        char text[2 * STORE_PLAN_MAX + WEB_PLAN_FIELDS];
        const char *f[WEB_PLAN_FIELDS];
        int ok = web_plan_fields(fp->callsign, fp->plan, text, sizeof text, f) == 0;
        buf_puts(b, "<tr><td>");
        html_put(b, fp->callsign);
        buf_puts(b, "</td><td>");
        if (ok) {
            html_put(b, f[3]);
            buf_puts(b, " → ");
            html_put(b, f[7]);
            buf_puts(b, ": ");
            html_put(b, f[14]);
        }
        buf_puts(b, "</td><td>");
        put_rfc3339(b, fp->updated_at);
        buf_puts(b, "</td><td>");
        put_rfc3339(b, fp->active_at + q->w->dep.fp_relink_s);
        buf_puts(b, "</td><td class=\"act\"><form method=\"post\" class=\"inline\" action=\"/flightplans/delete\">");
        csrf_field(b, &q->v);
        buf_puts(b, "<input type=\"hidden\" name=\"callsign\" value=\"");
        html_put(b, fp->callsign);
        buf_puts(b, "\"><button class=\"danger\">Delete</button></form></td></tr>");
    }
    if (q->n == 0)
        buf_puts(b, "<tr class=\"empty\"><td colspan=\"5\">No flight plans.</td></tr>");
    buf_puts(b, "</tbody></table><form method=\"post\" action=\"/flightplans\" class=\"card\"><h2>Prefile</h2>");
    csrf_field(b, &q->v);
    buf_puts(b, "<label>Callsign <input name=\"callsign\" required maxlength=\"10\" value=\"");
    html_put(b, form ? form[0] : "");
    buf_puts(b, "\"></label>");
    for (k = 0; k < WEB_PLAN_FIELDS; k++) {
        buf_puts(b, "<label>");
        buf_puts(b, plan_labels[k]);
        buf_puts(b, " <input name=\"");
        buf_puts(b, web_plan_names[k]);
        buf_puts(b, "\" value=\"");
        html_put(b, form ? form[k + 1] : "");
        buf_puts(b, k == 3 || k == 7 ? "\" required></label>" : "\"></label>");
    }
    buf_puts(b, "<button>Save flight plan</button></form>");
    page_end(q, NULL);
}

static void plans_finish(wreq *q)
{
    if (!gate(q, FSD_RATING_OBSERVER))
        return;
    plans_render(q, NULL);
    send_page(q, 200);
}

/* The form's values, kept in the request's spare room for a re-render. */
typedef struct {
    char v[WEB_PLAN_FIELDS + 1][STORE_PLAN_MAX];
} plan_form;

static void plan_post_page_work(wreq *q)
{
    plan_form *pf;
    const char *f[WEB_PLAN_FIELDS], *why = NULL;
    store_flightplan fp;
    int i, have = 0;
    if (!q->v.authed || q->v.u.network_rating < FSD_RATING_OBSERVER || q->w->dep.fp_relink_s <= 0)
        return;
    if ((pf = calloc(1, sizeof *pf)) == NULL)
        return;
    q->extra = pf;
    if (http_form_get(http_body(q->r), "callsign", pf->v[0], STORE_CALLSIGN_MAX) != 0)
        pf->v[0][0] = '\0';
    for (i = 0; pf->v[0][i]; i++)
        if (pf->v[0][i] >= 'a' && pf->v[0][i] <= 'z')
            pf->v[0][i] = (char)(pf->v[0][i] - 'a' + 'A');
    for (i = 0; i < WEB_PLAN_FIELDS; i++) {
        if (http_form_get(http_body(q->r), web_plan_names[i], pf->v[i + 1], STORE_PLAN_MAX) != 0)
            pf->v[i + 1][0] = '\0';
        f[i] = pf->v[i + 1];
    }
    memset(&fp, 0, sizeof fp);
    if (web_plan_compose(pf->v[0], f, fp.plan, sizeof fp.plan, &why) != 0) {
        size_t n = strlen(why);
        n = n < sizeof q->msg ? n : sizeof q->msg - 1u;
        memcpy(q->msg, why, n);
        q->msg[n] = '\0';
    } else if (web_plans_load(q) != 0) {
        memcpy(q->msg, "Could not save the flight plan.", 32);
    } else {
        for (i = 0; i < q->n; i++)
            have |= strcmp(q->fps[i].callsign, pf->v[0]) == 0;
        fp.cid = q->v.u.cid;
        memcpy(fp.callsign, pf->v[0], strlen(pf->v[0]) + 1);
        if (!have && q->n >= WEB_PLANS_PER_ACCOUNT)
            memcpy(q->msg, "Flight plan limit reached. Delete one first.", 45);
        else if (store_fp_put(q->w->dep.d, &fp, now_unix()) != 0)
            memcpy(q->msg, "Could not save the flight plan.", 32);
        else
            q->status = 1;
    }
    if (q->status != 1)
        plans_work(q);
}

static void plan_post_page_finish(wreq *q)
{
    plan_form *pf = q->extra;
    const char *form[WEB_PLAN_FIELDS + 1];
    int i;
    if (!gate(q, FSD_RATING_OBSERVER))
        return;
    if (q->status == 1 || pf == NULL) {
        redirect_msg(q, "/flightplans", q->status == 1 ? "Flight plan saved." : NULL, NULL);
        return;
    }
    for (i = 0; i <= WEB_PLAN_FIELDS; i++)
        form[i] = pf->v[i];
    plans_render(q, form);
    send_page(q, 400);
}

static void plan_delete_page_work(wreq *q)
{
    char cs[STORE_CALLSIGN_MAX];
    if (!q->v.authed || q->w->dep.fp_relink_s <= 0)
        return;
    if (http_form_get(http_body(q->r), "callsign", cs, sizeof cs) == 0)
        q->status = store_fp_delete(q->w->dep.d, q->v.u.cid, cs) == 0;
}

static void plan_delete_page_finish(wreq *q)
{
    if (!gate(q, FSD_RATING_OBSERVER))
        return;
    redirect_msg(q, "/flightplans", q->status ? "Flight plan deleted." : "No such flight plan.", NULL);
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

static int ieq(slice a, slice b)
{
    size_t i;
    if (a.n != b.n)
        return 0;
    for (i = 0; i < a.n; i++) {
        char x = a.p[i], y = b.p[i];
        if (x >= 'A' && x <= 'Z')
            x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z')
            y = (char)(y - 'A' + 'a');
        if (x != y)
            return 0;
    }
    return a.n > 0;
}

/* host[:port] without the scheme's default port. */
static slice authority(slice a, int https)
{
    const char *def = https ? ":443" : ":80";
    size_t n = strlen(def);
    while (a.n && (a.p[a.n - 1] == ' ' || a.p[a.n - 1] == '\t'))
        a.n--;
    if (a.n > n && memcmp(a.p + a.n - n, def, n) == 0)
        a.n -= n;
    return a;
}

/* Is a form post from one of our own pages? Browsers send Origin with every
 * POST; it must name this site as the request's Host, the proxy's
 * X-Forwarded-Host or API_SERVER_BASE_URL. A cross-site page cannot set
 * any of those. No Origin (non-browser clients) passes; the CSRF token
 * still applies to signed-in forms. This also stops login CSRF, where the
 * CSRF token cannot help because there is no session yet. */
static int same_origin(web *w, const http_req *r)
{
    slice o = http_header(r, "Origin"), x = http_header(r, "X-Forwarded-Host");
    settings_data sd;
    int https;
    size_t i;
    if (o.n == 0)
        return 1;
    if (slice_has_prefix(o, "https://"))
        https = 1;
    else if (slice_has_prefix(o, "http://"))
        https = 0;
    else
        return 0; /* "null" (sandboxed frames, data: URLs) and anything else */
    o = authority(slice_drop(o, https ? 8 : 7), https);
    if (ieq(o, authority(http_header(r, "Host"), https)))
        return 1;
    for (i = 0; i < x.n && x.p[i] != ','; i++)
        ;
    if (ieq(o, authority(slice_make(x.p, i), https)))
        return 1;
    settings_get(w->dep.s, &sd);
    if (strncmp(sd.api_base_url, "https://", 8) == 0 || strncmp(sd.api_base_url, "http://", 7) == 0) {
        slice b = slice_drop(slice_cstr(sd.api_base_url), sd.api_base_url[4] == 's' ? 8 : 7);
        for (i = 0; i < b.n && b.p[i] != '/'; i++)
            ;
        if (ieq(o, authority(slice_make(b.p, i), sd.api_base_url[4] == 's')))
            return 1;
    }
    return 0;
}

/* A browser opening an address, not a script or a picture on a page. */
static int wants_html(const http_req *r)
{
    slice a = http_header(r, "Accept");
    for (; a.n >= 9; a = slice_drop(a, 1))
        if (slice_has_prefix(a, "text/html"))
            return 1;
    return 0;
}

int pages_route(web *w, http_req *r)
{
    slice m = http_method(r), p = http_path(r);
    int get = slice_eq_cstr(m, "GET") || slice_eq_cstr(m, "HEAD"), post = slice_eq_cstr(m, "POST"), id = 0;

    if (post && !same_origin(w, r)) {
        respond_text(r, 403, "Cross-site form submission refused.\n");
        return 1;
    }

    if (get && slice_eq_cstr(p, "/"))
        return start(w, r, NULL, overview_finish, 0);
    if (get && slice_eq_cstr(p, "/login"))
        return start(w, r, NULL, login_get_finish, 0);
    if (post && slice_eq_cstr(p, "/login")) {
        start_password_job(w, r, login_post_work, login_post_finish, NULL);
        return 1;
    }
    if (post && slice_eq_cstr(p, "/logout"))
        return start(w, r, logout_work, logout_finish, 0);
    if (post && (slice_eq_cstr(p, "/online/kick") || slice_eq_cstr(p, "/online/message") ||
                 slice_eq_cstr(p, "/online/broadcast")))
        return start(w, r, online_action_work, online_action_finish, 0);
    if (get && slice_eq_cstr(p, "/users"))
        return start(w, r, users_work, users_finish, 0);
    if (get && slice_eq_cstr(p, "/users/new"))
        return start(w, r, user_get_work, user_get_finish, 0);
    if (post && slice_eq_cstr(p, "/users/new"))
        return start(w, r, user_post_work, user_post_finish, 0);
    if (path_param_int(p, "/users/", &id) == 0) {
        slice rest = slice_drop(p, 7);
        while (rest.n && rest.p[0] != '/')
            rest = slice_drop(rest, 1);
        if (get && rest.n == 0)
            return start(w, r, user_get_work, user_get_finish, id);
        if (post && rest.n == 0)
            return start(w, r, user_post_work, user_post_finish, id);
        if (post && slice_eq_cstr(rest, "/delete"))
            return start(w, r, user_delete_work, user_delete_finish, id);
    }
    if (get && slice_eq_cstr(p, "/settings"))
        return start(w, r, NULL, settings_finish, 0);
    if (post && (slice_eq_cstr(p, "/settings")))
        return start(w, r, settings_post_work, settings_post_finish, 0);
    if (post && slice_eq_cstr(p, "/settings/rotate"))
        return start(w, r, settings_rotate_work, settings_post_finish, 0);
    if (get && slice_eq_cstr(p, "/tokens"))
        return start(w, r, tokens_work, tokens_finish, 0);
    if (post && slice_eq_cstr(p, "/tokens"))
        return start(w, r, tokens_post_work, tokens_post_finish, 0);
    if (post && path_param_int(p, "/tokens/", &id) == 0)
        return start(w, r, token_delete_work, token_delete_finish, id);
    if (get && slice_eq_cstr(p, "/flightplans"))
        return start(w, r, plans_work, plans_finish, 0);
    if (post && slice_eq_cstr(p, "/flightplans"))
        return start(w, r, plan_post_page_work, plan_post_page_finish, 0);
    if (post && slice_eq_cstr(p, "/flightplans/delete"))
        return start(w, r, plan_delete_page_work, plan_delete_page_finish, 0);
    if (get && slice_eq_cstr(p, "/account"))
        return start(w, r, NULL, account_finish, 0);
    if (post && slice_eq_cstr(p, "/account/password")) {
        start_password_job(w, r, password_work, password_finish, NULL);
        return 1;
    }
    if (get && !slice_has_prefix(p, "/api/") && wants_html(r)) {
        pages_note(w, r, 404, "Not found", "There is no page at this address.");
        return 1;
    }
    return 0;
}

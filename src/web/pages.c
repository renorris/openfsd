/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Server-rendered web UI. Works without JavaScript; the overview map and
 * live table are an optional enhancement (static/live.js).
 */
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "core/json.h"
#include "crypto/crypto.h"
#include "net/fs.h"
#include "text/web.h"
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

/* From -1; the first two are texts. */
static const char *const rating_names[] = {NULL, NULL, "OBS", "S1", "S2", "S3", "C1",
                                           "C2", "C3", "I1",  "I2", "I3", "SUP", "ADM"};
static const char *const facility_names[] = {"OBS", "FSS", "DEL", "GND", "TWR", "APP", "CTR"};

static const char *facility_name(int f) { return f >= 0 && f <= 6 ? facility_names[f] : "?"; }

/* ---- texts ----
 *
 * The HTML is here and the words are in locale/. A text has no markup: all
 * of it is escaped, and so is what goes into it. */

static void put_text(wreq *q, text_ref t) { html_put(&q->out, text_get(q->lang, t)); }

/* HTML of ours, with the next text (a text_ref) in place of each {}. */
static void put_html(wreq *q, const char *html, ...)
{
    va_list ap;
    const char *at;
    va_start(ap, html);
    while ((at = strstr(html, "{}")) != NULL) {
        buf_put(&q->out, html, (size_t)(at - html));
        put_text(q, va_arg(ap, text_ref));
        html = at + 2;
    }
    va_end(ap);
    buf_puts(&q->out, html);
}

/* For put_marked: where in a text its html[0] and html[1] go. */
#define MARK_1 "\001"
#define MARK_2 "\002"

static void put_formatted(wreq *q, const char *const html[2], const char *fmt, va_list ap) TEXT_PRINTF(3, 0);
static void put_formatted(wreq *q, const char *const html[2], const char *fmt, va_list ap)
{
    char room[512], *text = room, *p;
    va_list again;
    int n;
    va_copy(again, ap);
    n = text_vsnprintf(room, sizeof room, fmt, ap);
    if (n >= (int)sizeof room && (text = malloc((size_t)n + 1u)) != NULL)
        text_vsnprintf(text, (size_t)n + 1u, fmt, again);
    va_end(again);
    if (n < 0 || text == NULL) {
        q->out.err = 1;
        return;
    }
    for (p = text; html != NULL && *p != '\0';) {
        size_t run = strcspn(p, MARK_1 MARK_2);
        html_put_n(&q->out, p, run);
        p += run;
        if (*p != '\0')
            buf_puts(&q->out, html[*p++ - 1]);
    }
    html_put(&q->out, p);
    if (text != room)
        free(text);
}

/* A text with placeholders: put_textf(q, TL(q->lang, web_user_heading), cid). */
static void put_textf(wreq *q, const char *fmt, ...) TEXT_PRINTF(2, 3);
static void put_textf(wreq *q, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    put_formatted(q, NULL, fmt, ap);
    va_end(ap);
}

/* A text with HTML of ours inside: a link's {link_start} and {link_end} are
 * MARK_1 and MARK_2, and html has "<a ...>" and "</a>". Nothing that people
 * typed goes into such a text. */
static void put_marked(wreq *q, const char *const html[2], const char *fmt, ...) TEXT_PRINTF(3, 4);
static void put_marked(wreq *q, const char *const html[2], const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    put_formatted(q, html, fmt, ap);
    va_end(ap);
}

static void put_rating(wreq *q, int r)
{
    if (r == -1 || r == 0)
        put_text(q, r == 0 ? TR(web_live_rating_suspended) : TR(web_live_rating_inactive));
    else
        buf_puts(&q->out, r > 0 && r <= 12 ? rating_names[r + 1] : "?");
}

/* ---- layout ---- */

/* The tab's icon, here in the page: without one, browsers ask for /favicon.ico
 * and log that it is missing. */
#define ICON                                                                                                       \
    "data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24'%3E%3Crect width='24' "       \
    "height='24' rx='5' fill='%231f5fbf'/%3E%3Cpath fill='%23fff' transform='translate(2.4 2.4) scale(.8)' "       \
    "d='M12 1.8c.8 0 1.3.9 1.3 2.2v5l7.9 4.6v1.8l-7.9-2.4v5.3l2.5 1.8v1.5L12 20.6l-3.8 1v-1.5l2.5-1.8v-5.3l-7.9 "  \
    "2.4v-1.8l7.9-4.6V4c0-1.3.5-2.2 1.3-2.2z'/%3E%3C/svg%3E"

/* The sign of the language menu: people who cannot read the page know it. */
#define GLOBE                                                                                                      \
    "<svg viewBox=\"0 0 24 24\" width=\"16\" height=\"16\" fill=\"none\" stroke=\"currentColor\" "                   \
    "stroke-width=\"1.8\" aria-hidden=\"true\"><circle cx=\"12\" cy=\"12\" r=\"9.5\"/><path d=\"M2.5 12h19M12 2.5c3 "  \
    "2.6 4.2 6 4.2 9.5s-1.2 6.9-4.2 9.5c-3-2.6-4.2-6-4.2-9.5s1.2-6.9 4.2-9.5z\"/></svg>"

static void nav_link(wreq *q, const char *href, text_ref label)
{
    buf_puts(&q->out, "<a href=\"");
    buf_puts(&q->out, href);
    put_html(q, "\">{}</a>", label);
}

static void csrf_field(buf *b, const viewer *v)
{
    buf_puts(b, "<input type=\"hidden\" name=\"csrf\" value=\"");
    buf_puts(b, v->csrf);
    buf_puts(b, "\">");
}

/* Messages a redirect may carry, by a code: ?msg=saved. Only these are shown,
 * so a link cannot put words of an attacker's choosing on our pages. Add any
 * new message passed to redirect_msg (directly or via q->why) here. */
static const struct {
    const char *code;
    text_ref text;
    int refused; /* what was asked for did not happen */
} flashes[] = {
    {"please_sign_in", TR(web_flash_please_sign_in), 0},
    {"signed_in", TR(web_flash_signed_in), 0},
    {"signed_out", TR(web_flash_signed_out), 0},
    {"disconnected", TR(web_flash_disconnected), 0},
    {"message_sent", TR(web_flash_message_sent), 0},
    {"broadcast_sent", TR(web_flash_broadcast_sent), 0},
    {"saved", TR(web_flash_saved), 0},
    {"user_created", TR(web_flash_user_created), 0},
    {"user_deleted", TR(web_flash_user_deleted), 0},
    {"secret_rotated", TR(web_flash_secret_rotated), 0},
    {"token_revoked", TR(web_flash_token_revoked), 0},
    {"password_changed", TR(web_flash_password_changed), 0},
    {"plan_saved", TR(web_flash_plan_saved), 0},
    {"plan_deleted", TR(web_flash_plan_deleted), 0},
    {"form_expired", TR(web_flash_form_expired), 1},
    {"not_online", TR(web_flash_not_online), 1},
    {"nothing_to_send", TR(web_flash_nothing_to_send), 1},
    {"kick_refused", TR(web_flash_kick_refused), 1},
    {"no_such_user", TR(web_flash_no_such_user), 1},
    {"confirm_delete", TR(web_flash_confirm_delete), 1},
    {"delete_yourself", TR(web_flash_delete_yourself), 1},
    {"delete_refused", TR(web_flash_delete_refused), 1},
    {"delete_failed", TR(web_flash_delete_failed), 1},
    {"confirm_rotate", TR(web_flash_confirm_rotate), 1},
    {"rotate_failed", TR(web_flash_rotate_failed), 1},
    {"no_such_token", TR(web_flash_no_such_token), 1},
    {"both_fields", TR(web_flash_both_fields), 1},
    {"password_length", TR(web_flash_password_length), 1},
    {"password_wrong", TR(web_flash_password_wrong), 1},
    {"password_not_saved", TR(web_flash_password_not_saved), 1},
    {"no_such_plan", TR(web_flash_no_such_plan), 1},
    {"airports_accepted", TR(web_flash_airports_accepted), 0},
    {"airports_deleted", TR(web_flash_airports_deleted), 0},
    {"airports_confirm", TR(web_flash_airports_confirm), 1},
    {"airports_not_saved", TR(web_flash_airports_not_saved), 1},
    {"language_saved", TR(web_flash_language_saved), 0},
    {"language_not_kept", TR(web_flash_language_not_kept), 1},
};
#define N_FLASHES (sizeof flashes / sizeof flashes[0])

/* The index of the message with this code, or with this text; N_FLASHES when there is none. */
static size_t find_flash(const char *code, text_ref text)
{
    size_t i;
    for (i = 0; i < N_FLASHES; i++)
        if (code != NULL ? strcmp(flashes[i].code, code) == 0 : flashes[i].text == text)
            break;
    return i;
}

/* Where a form of this page leads back to: the page itself, without the
 * message it may have been opened with. */
static void put_back_field(wreq *q)
{
    slice query = http_query(q->r);
    char msg[64];
    buf_puts(&q->out, "<input type=\"hidden\" name=\"back\" value=\"");
    html_put_n(&q->out, http_path(q->r).p, http_path(q->r).n);
    if (query.n > 0 && http_form_get(query, "msg", msg, sizeof msg) != 0) {
        buf_putc(&q->out, '?');
        html_put_n(&q->out, query.p, query.n);
    }
    buf_puts(&q->out, "\">");
}

/* "Same as this browser (English)": no choice of one's own. */
static void put_browser_choice(wreq *q)
{
    put_textf(q, TL(q->lang, web_language_browser), text_langs[browser_lang(q->r)].name);
}

/* The menu at the top of every page. Without a script: a button for each
 * language, by its own name. With one language there is nothing to choose. */
static void put_language_menu(wreq *q)
{
    buf *b = &q->out;
    int i;
    if (TEXT_LANGS < 2)
        return;
    buf_puts(b, "<details class=\"lang\"><summary title=\"");
    put_text(q, TR(web_language_title));
    buf_puts(b, "\">" GLOBE);
    html_put(b, text_langs[q->lang].name);
    buf_puts(b, "</summary><form method=\"post\" action=\"/language\">");
    if (q->v.via_session)
        csrf_field(b, &q->v);
    put_back_field(q);
    buf_puts(b, q->lang_chosen ? "<button name=\"language\" value=\"\">"
                               : "<button name=\"language\" value=\"\" aria-current=\"true\">");
    put_browser_choice(q);
    buf_puts(b, "</button>");
    for (i = 0; i < TEXT_LANGS; i++) {
        buf_puts(b, "<button name=\"language\" value=\"");
        html_put(b, text_langs[i].tag);
        buf_puts(b, "\" lang=\"");
        html_put(b, text_langs[i].tag);
        buf_puts(b, q->lang_chosen && i == q->lang ? "\" aria-current=\"true\">" : "\">");
        html_put(b, text_langs[i].name);
        buf_puts(b, "</button>");
    }
    buf_puts(b, "</form></details>");
}

static void page_start(wreq *q, text_ref title)
{
    buf *b = &q->out;
    settings_data sd;
    char code[32];
    size_t fl;
    settings_get(q->w->dep.s, &sd);
    buf_puts(b, "<!DOCTYPE html><html lang=\"");
    html_put(b, text_langs[q->lang].tag);
    buf_puts(b, "\"><head><meta charset=\"utf-8\">"
                "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
                "<link rel=\"icon\" href=\"" ICON "\"><link rel=\"stylesheet\" href=\"");
    buf_puts(b, asset_url("/static/app.css"));
    buf_puts(b, "\">");
    if (q->refresh_s > 0) {
        buf_puts(b, "<meta http-equiv=\"refresh\" content=\"");
        buf_put_i64(b, q->refresh_s);
        buf_puts(b, "\">");
    }
    buf_puts(b, "<title>");
    put_text(q, title);
    buf_puts(b, " · ");
    html_put(b, sd.server_ident);
    buf_puts(b, "</title></head><body><header><a class=\"brand\" href=\"/\">");
    html_put(b, sd.server_ident);
    buf_puts(b, "</a><nav>");
    nav_link(q, "/", TR(web_nav_overview));
    if (viewer_at_least(&q->v, FSD_RATING_SUPERVISOR))
        nav_link(q, "/users", TR(web_nav_users));
    if (viewer_at_least(&q->v, FSD_RATING_ADMINISTRATOR))
        nav_link(q, "/settings", TR(web_nav_settings));
    if (q->v.authed) {
        nav_link(q, "/flightplans", TR(web_nav_flight_plans));
        nav_link(q, "/tokens", TR(web_nav_tokens));
        nav_link(q, "/account", TR(web_nav_account));
        buf_puts(b, "<form method=\"post\" action=\"/logout\" class=\"inline\">");
        csrf_field(b, &q->v);
        buf_puts(b, "<button class=\"link\">");
        put_textf(q, TL(q->lang, web_nav_sign_out), q->v.u.cid);
        buf_puts(b, "</button></form>");
    } else {
        nav_link(q, "/login", TR(web_nav_sign_in));
    }
    put_language_menu(q);
    buf_puts(b, "</nav></header><main>");
    if (q->w->dep.fsd_plaintext_public && viewer_at_least(&q->v, FSD_RATING_SUPERVISOR))
        put_html(q, "<p class=\"flash error\" id=\"plaintext-fsd\">{}</p>", TR(web_page_plaintext_fsd));
    if (http_form_get(http_query(q->r), "msg", code, sizeof code) == 0 && (fl = find_flash(code, NULL)) < N_FLASHES)
        put_html(q, flashes[fl].refused ? "<p class=\"flash error\">{}</p>" : "<p class=\"flash\">{}</p>",
                 flashes[fl].text);
    if (q->why != NULL)
        put_html(q, "<p class=\"flash error\">{}</p>", q->why);
}

/* The texts of live.js ([web.live]) for its page: data, which no browser
 * runs. Nothing in them can end the element they are in. */
static void put_live_texts(wreq *q)
{
    const tx_web_live_text *t;
    buf json;
    size_t i;
    buf_init(&json, 256u * 1024u);
    for (t = tx_web_live; t->name != NULL; t++) {
        buf_putc(&json, t == tx_web_live ? '{' : ',');
        json_put_string(&json, t->name);
        buf_putc(&json, ':');
        json_put_string(&json, t->text[q->lang]);
    }
    buf_putc(&json, '}');
    buf_puts(&q->out, "<script type=\"application/json\" id=\"text\">");
    for (i = 0; i < json.len; i++)
        if (json.p[i] == '<')
            buf_puts(&q->out, "\\u003c");
        else
            buf_putc(&q->out, json.p[i]);
    buf_puts(&q->out, "</script>");
    q->out.err |= json.err;
    buf_free(&json);
}

static void page_end(wreq *q, const char *script)
{
    buf_puts(&q->out, "</main><footer>openfsd ");
    html_put(&q->out, q->w->dep.version);
    put_html(q, " &middot; {}</footer>", TR(web_page_footer));
    if (script) {
        put_live_texts(q);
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

/* msg: one of flashes, or NULL. */
static void redirect_msg(wreq *q, const char *path, text_ref msg, const char *extra_headers)
{
    buf loc;
    size_t fl = msg != NULL ? find_flash(NULL, msg) : N_FLASHES;
    buf_init(&loc, 1024);
    buf_puts(&loc, path);
    if (fl < N_FLASHES) {
        buf_puts(&loc, strchr(path, '?') ? "&msg=" : "?msg=");
        url_put(&loc, flashes[fl].code);
    }
    buf_putc(&loc, '\0');
    respond_redirect(q->r, loc.err ? "/" : loc.p, extra_headers);
    buf_free(&loc);
    wreq_free(q);
}

/* A page that only says something: q->title, q->why the text, q->cid the
 * status. */
static void note_finish(wreq *q)
{
    text_ref text = q->why;
    q->why = NULL; /* not twice */
    page_start(q, q->title);
    put_html(q, "<h1>{}</h1><p>{}</p>", q->title, text);
    page_end(q, NULL);
    send_page(q, q->cid);
}

void pages_note(web *w, http_req *r, int status, text_ref title, text_ref text)
{
    wreq *q = wreq_new(w, r, NULL, note_finish);
    if (q == NULL)
        return;
    q->cid = status;
    q->title = title;
    q->why = text;
    wreq_submit(q);
}

/* Gate for pages: redirect anonymous users to /login, others get 403. */
static int gate(wreq *q, int rating)
{
    if (!q->v.authed) {
        redirect_msg(q, "/login", q->why != NULL ? q->why : TR(web_flash_please_sign_in), NULL);
        return 0;
    }
    if (q->v.u.network_rating < rating) {
        page_start(q, TR(web_note_forbidden_title));
        put_html(q, "<h1>{}</h1><p>{}</p>", TR(web_note_forbidden_title), TR(web_note_forbidden));
        page_end(q, NULL);
        send_page(q, 403);
        return 0;
    }
    return 1;
}

static void put_rating_select(wreq *q, const char *name, int selected, int max)
{
    buf *b = &q->out;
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
        put_rating(q, r);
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

static void kick_form(wreq *q, const char *id)
{
    buf *b = &q->out;
    buf_puts(b, "<form method=\"post\" action=\"/online/kick\" class=\"inline\">");
    csrf_field(b, &q->v);
    buf_puts(b, "<input type=\"hidden\" name=\"id\" value=\"");
    buf_puts(b, id);
    put_html(q, "\"><input name=\"reason\" placeholder=\"{}\" size=\"12\"><button class=\"danger\">{}</button></form>",
             TR(web_overview_kick_reason), TR(web_overview_kick));
}

/* The columns of the two tables, which live.js fills by number and
 * tests/web/live_check.js finds here. */
#define LIVE_COLUMNS 7
static const text_ref atc_columns[LIVE_COLUMNS] = {
    TR(web_overview_column_callsign), TR(web_overview_column_name),     TR(web_overview_column_rating),
    TR(web_overview_column_frequency), TR(web_overview_column_facility), TR(web_overview_column_range),
    TR(web_overview_column_client)};
static const text_ref pilots_columns[LIVE_COLUMNS] = {
    TR(web_overview_column_callsign), TR(web_overview_column_name),  TR(web_overview_column_rating),
    TR(web_overview_column_altitude), TR(web_overview_column_speed), TR(web_overview_column_squawk),
    TR(web_overview_column_client)};

static void live_head(wreq *q, const char *table, const text_ref columns[LIVE_COLUMNS], int sup)
{
    buf *b = &q->out;
    int i;
    buf_puts(b, "<table id=\"");
    buf_puts(b, table);
    buf_puts(b, sup ? "\" class=\"live sup\"><thead><tr>" : "\" class=\"live\"><thead><tr>");
    for (i = 0; i < LIVE_COLUMNS; i++)
        put_html(q, "<th>{}</th>", columns[i]);
    buf_puts(b, sup ? "<th class=\"act\"></th></tr></thead><tbody>" : "</tr></thead><tbody>");
}

static void live_empty(wreq *q, text_ref text, int sup)
{
    buf_puts(&q->out, sup ? "<tr class=\"empty\"><td colspan=\"8\">" : "<tr class=\"empty\"><td colspan=\"7\">");
    put_html(q, "{}</td></tr>", text);
}

static void row(void *ctx, const fsd_online *o)
{
    table_ctx *t = ctx;
    wreq *q = t->q;
    buf *b = &q->out;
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
        put_html(q, " <span class=\"muted\" title=\"{}\">v2</span>", TR(web_live_v2_session));
    buf_puts(b, "</td><td>");
    html_put(b, o->real_name);
    buf_puts(b, " <span class=\"muted\">");
    buf_put_i64(b, o->cid);
    buf_puts(b, "</span></td><td>");
    put_rating(q, o->rating);
    buf_puts(b, "</td>");
    if (t->atc) {
        buf_puts(b, "<td>");
        html_put(b, o->frequency[0] ? o->frequency : "—");
        buf_puts(b, "</td><td>");
        buf_puts(b, facility_name(o->facility));
        buf_puts(b, "</td><td>");
        put_textf(q, TL(q->lang, web_live_range), o->vis_range_nm);
        buf_puts(b, "</td>");
    } else {
        buf_puts(b, "<td>");
        put_textf(q, TL(q->lang, web_live_altitude), o->altitude);
        buf_puts(b, "</td><td>");
        put_textf(q, TL(q->lang, web_live_speed), o->groundspeed);
        buf_puts(b, "</td><td>");
        html_put(b, o->transponder);
        buf_puts(b, "</td>");
    }
    buf_puts(b, "<td>");
    html_put(b, o->client_name[0] ? o->client_name : "—");
    buf_puts(b, "</td>");
    if (t->can_kick && viewer_can_kick(&q->v, o->cid, o->max_rating)) {
        buf_puts(b, "<td class=\"act\">");
        kick_form(q, id);
        buf_puts(b, "</td>");
    } else if (t->can_kick) {
        buf_puts(b, "<td class=\"act\"></td>");
    }
    buf_puts(b, "</tr>");
}

/* Controllers and pilots online. sup: with the buttons that disconnect them. */
static void online_tables(wreq *q, int sup)
{
    buf *b = &q->out;
    table_ctx t;
    memset(&t, 0, sizeof t);
    t.q = q;
    t.can_kick = sup;
    put_html(q, "<h2>{}</h2>", TR(web_overview_controllers));
    live_head(q, "atc", atc_columns, sup);
    t.atc = 1;
    fsd_each_online(q->w->dep.fsd, row, &t);
    if (t.n == 0)
        live_empty(q, TR(web_live_no_controllers), sup);
    put_html(q, "</tbody></table><h2>{}</h2>", TR(web_overview_pilots));
    live_head(q, "pilots", pilots_columns, sup);
    t.atc = 0;
    t.n = 0;
    fsd_each_online(q->w->dep.fsd, row, &t);
    if (t.n == 0)
        live_empty(q, TR(web_live_no_pilots), sup);
    buf_puts(b, "</tbody></table>");
}

/* With many people online the tables are most of the work of the page, and the
 * same for everybody: then they may be as old as a live page's (SNAP_MIN_AGE_MS),
 * which the page's stream brings up to date. */
#define TABLES_SHARED_FROM 100u
#define TABLES_AGE_MS 1000
#define TABLES_KEEP_MS 10000

static void put_tables(wreq *q, int sup)
{
    tables_cache *c = &q->w->tables[q->lang];
    size_t from = q->out.len;
    long long now = loop_now_ms();
    if (sup || fsd_count(q->w->dep.fsd) < TABLES_SHARED_FROM) {
        online_tables(q, sup);
        return;
    }
    if (c->b.len > 0 && now - c->ms < TABLES_AGE_MS) {
        buf_put(&q->out, c->b.p, c->b.len);
        return;
    }
    online_tables(q, 0);
    buf_free(&c->b);
    buf_init(&c->b, q->out.limit);
    c->ms = now;
    if (!q->out.err)
        buf_put(&c->b, q->out.p + from, q->out.len - from);
    if (c->b.err)
        buf_free(&c->b);
}

void pages_tick(web *w, long long now_ms)
{
    int i;
    for (i = 0; i < TEXT_LANGS; i++)
        if (w->tables[i].b.p != NULL && now_ms - w->tables[i].ms > TABLES_KEEP_MS)
            buf_free(&w->tables[i].b);
}

void pages_free(web *w)
{
    int i;
    for (i = 0; i < TEXT_LANGS; i++)
        buf_free(&w->tables[i].b);
}

/* The openfsd client, for the network's join link. */
#define CLIENT_LINK "<a href=\"https://github.com/renorris/openfsd/releases\" rel=\"noopener\">"

static void overview_finish(wreq *q)
{
    static const char *const get_client[2] = {CLIENT_LINK, "</a>"};
    static const char *const sign_in[2] = {"<a href=\"/login\">", "</a>"};
    buf *b = &q->out, count;
    const char *part[2] = {NULL, NULL};
    int sup = viewer_at_least(&q->v, FSD_RATING_SUPERVISOR);
    page_start(q, TR(web_nav_overview));
    buf_puts(b, "<section class=\"stats\"><div>");
    buf_init(&count, 256);
    buf_puts(&count, "<strong id=\"n-total\">");
    buf_put_u64(&count, fsd_count(q->w->dep.fsd));
    buf_puts(&count, "</strong>");
    buf_putc(&count, '\0');
    part[0] = count.err ? "" : count.p;
    put_marked(q, part, TL(q->lang, web_overview_online), MARK_1);
    buf_free(&count);
    put_html(q, "</div><div class=\"muted\"><span id=\"live-state\">{}</span> <a href=\"/\">{}</a></div></section>",
             TR(web_overview_no_script), TR(web_overview_refresh));
    /* The join link has the server's public key, and whoever has that gets answers on the v2 port
     * (transport/knock.c): it is only for people who are signed in. */
    if (q->w->dep.v2 && !q->v.authed) {
        buf_puts(b, "<div class=\"join\"><p class=\"muted\">");
        put_marked(q, sign_in, TL(q->lang, web_overview_join_sign_in), MARK_1, MARK_2);
        buf_puts(b, "</p></div>");
    } else if (q->w->dep.v2 && v2srv_join_link(q->w->dep.v2)[0]) {
        buf link; /* it opens the openfsd client (docs/client.md) */
        buf_puts(b, "<div class=\"join\"><a class=\"button\" id=\"join\" href=\"");
        html_put(b, v2srv_join_link(q->w->dep.v2));
        put_html(q, "\">{}</a><p class=\"muted\">{} ", TR(web_overview_join), TR(web_overview_join_opens));
        put_marked(q, get_client, TL(q->lang, web_overview_join_get), MARK_1, MARK_2);
        buf_puts(b, "<br>");
        buf_init(&link, 4096);
        buf_puts(&link, "<code id=\"join-link\">");
        html_put(&link, v2srv_join_link(q->w->dep.v2));
        buf_puts(&link, "</code>");
        buf_putc(&link, '\0');
        part[0] = link.err ? "" : link.p;
        put_marked(q, part, TL(q->lang, web_overview_join_paste), MARK_1);
        buf_free(&link);
        buf_puts(b, "</p></div>");
    }
    buf_puts(b, "<div id=\"map\" class=\"map\" hidden></div>");
    if (sup) {
        put_html(q, "<details class=\"panel\"><summary>{}</summary>"
                    "<form method=\"post\" action=\"/online/broadcast\" class=\"row\">", TR(web_overview_send_message));
        csrf_field(b, &q->v);
        put_html(q, "<input name=\"text\" placeholder=\"{}\" required maxlength=\"400\"><button>{}</button></form>"
                    "<form method=\"post\" action=\"/online/message\" class=\"row\">",
                 TR(web_overview_everyone_hint), TR(web_overview_broadcast));
        csrf_field(b, &q->v);
        put_html(q, "<input name=\"callsign\" placeholder=\"{}\" required size=\"10\">"
                    "<input name=\"text\" placeholder=\"{}\" required maxlength=\"400\">"
                    "<button>{}</button></form></details>",
                 TR(web_overview_callsign_hint), TR(web_overview_message_hint), TR(web_overview_send));
    }
    if (sup) {
        /* for the rows live.js adds (viewer_can_kick, as far as it can tell) */
        buf_puts(b, "<template id=\"kick\" data-cid=\"");
        buf_put_i64(b, q->v.u.cid);
        buf_puts(b, "\" data-rating=\"");
        buf_put_i64(b, q->v.u.network_rating);
        buf_puts(b, "\">");
        kick_form(q, "");
        buf_puts(b, "</template>");
    }
    put_tables(q, sup);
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
    text_ref msg;
    fsd_online o;
    if (q->status != 1) {
        if (!gate(q, FSD_RATING_SUPERVISOR))
            return;
    }
    if (slice_eq_cstr(p, "/online/kick") && target_find(q->w, q->str2, &o) == 0 &&
        !viewer_can_kick(&q->v, o.cid, o.max_rating))
        msg = TR(web_flash_kick_refused);
    else if (slice_eq_cstr(p, "/online/kick"))
        msg = target_kick(q->w, q->str2, q->str) == 0 ? TR(web_flash_disconnected) : TR(web_flash_not_online);
    else if (slice_eq_cstr(p, "/online/message"))
        msg = !q->str[0] ? TR(web_flash_nothing_to_send)
              : target_message(q->w, q->str2, q->str) == 0 ? TR(web_flash_message_sent)
                                                           : TR(web_flash_not_online);
    else {
        if (q->str[0])
            fsd_broadcast(q->w->dep.fsd, q->str);
        msg = q->str[0] ? TR(web_flash_broadcast_sent) : TR(web_flash_nothing_to_send);
    }
    redirect_msg(q, "/", msg, NULL);
}

/* ---- login / logout ---- */

static void login_form(wreq *q, int status)
{
    page_start(q, TR(web_login_title));
    put_html(q, "<h1>{}</h1><form method=\"post\" action=\"/login\" class=\"card\">"
                "<label>{} <input name=\"cid\" inputmode=\"numeric\" autocomplete=\"username\" required></label>"
                "<label>{} <input name=\"password\" type=\"password\" autocomplete=\"current-password\" "
                "required></label><button>{}</button></form>",
             TR(web_login_title), TR(web_login_cid), TR(web_login_password), TR(web_login_sign_in));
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

/* Whose password it is; 0: it does not say. */
static int login_post_cid(const http_req *r)
{
    char cid_s[32];
    int cid;
    return http_form_get(http_body(r), "cid", cid_s, sizeof cid_s) == 0 &&
                   slice_to_int(slice_cstr(cid_s), 1, 2147483647, &cid) == 0
               ? cid
               : 0;
}

static void login_post_work(wreq *q)
{
    char pw[256], sid[48];
    unsigned char raw[32], csrf[32], h[32];
    int cid = q->guard.cid, rc = AUTH_WRONG; /* cid: login_post_cid's */
    store_user now;
    q->status = 0;
    if (cid == 0 || http_form_get(http_body(q->r), "password", pw, sizeof pw) != 0 ||
        (rc = web_password(q, cid, pw, FSD_RATING_OBSERVER, &q->user)) != 0) {
        /* With a store that does not answer, nobody knows whether it is wrong. */
        q->why = rc == AUTH_NO_ANSWER || store_unavailable(q->w->dep.d) != NULL ? TR(web_login_failed)
                                                                                : TR(web_login_wrong);
        return;
    }
    if (crypto_random(raw, 32) != 0 || crypto_random(csrf, 32) != 0)
        return;
    sha256(raw, 32, h);
    if (store_session_create(q->w->dep.d, h, cid, csrf, now_unix() + SESSION_TTL) != 0)
        return;
    /* Whoever changes the account from here on deletes this session too. Was it
     * changed before, after the password was looked at? */
    if (store_user_get(q->w->dep.d, cid, &now) != 0 || now.token_epoch != q->user.token_epoch ||
        strcmp(now.password_hash, q->user.password_hash) != 0) {
        (void)store_session_delete(q->w->dep.d, h);
        q->pw_outcome = PWG_UNCHECKED;
        q->why = TR(web_login_failed);
        return;
    }
    store_session_purge(q->w->dep.d, now_unix());
    store_session_trim(q->w->dep.d, cid, SESSIONS_PER_ACCOUNT);
    sid[base64_encode(raw, 32, sid, 1)] = '\0';
    memcpy(q->str2, sid, strlen(sid) + 1);
    q->status = 1;
}

/* The end of a cookie: over HTTPS only, where the site is on it. */
static void put_secure(wreq *q, buf *h)
{
    settings_data sd;
    settings_get(q->w->dep.s, &sd);
    if (strncmp(sd.api_base_url, "https://", 8) == 0 || slice_eq_cstr(http_header(q->r, "X-Forwarded-Proto"), "https"))
        buf_puts(h, "; Secure");
}

static void login_post_finish(wreq *q)
{
    buf h;
    if (q->status != 1) {
        if (q->why == NULL)
            q->why = TR(web_login_failed);
        q->v.authed = 0;
        login_form(q, 401);
        return;
    }
    buf_init(&h, 512);
    buf_puts(&h, "Set-Cookie: " SESSION_COOKIE "=");
    buf_puts(&h, q->str2);
    buf_puts(&h, "; Path=/; HttpOnly; SameSite=Lax; Max-Age=");
    buf_put_i64(&h, SESSION_TTL);
    put_secure(q, &h);
    buf_puts(&h, "\r\n");
    buf_putc(&h, '\0');
    redirect_msg(q, "/", TR(web_flash_signed_in), h.p);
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
        redirect_msg(q, "/", q->why, NULL);
        return;
    }
    redirect_msg(q, "/", TR(web_flash_signed_out),
                 "Set-Cookie: " SESSION_COOKIE "=; Path=/; HttpOnly; SameSite=Lax; Max-Age=0\r\n");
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

static void page_link(wreq *q, const char *query, int page, text_ref label)
{
    buf *b = &q->out;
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
    put_html(q, "\">{}</a>", label);
}

static void users_finish(wreq *q)
{
    buf *b = &q->out;
    int i, pages;
    if (!gate(q, FSD_RATING_SUPERVISOR))
        return;
    page_start(q, TR(web_users_title));
    put_html(q, "<h1>{}</h1><form method=\"get\" action=\"/users\" class=\"row\">"
                "<input name=\"q\" placeholder=\"{}\" value=\"", TR(web_users_title), TR(web_users_search_hint));
    html_put(b, q->str2);
    put_html(q, "\"><button>{}</button><a class=\"button\" href=\"/users/new\">{}</a></form>",
             TR(web_users_search), TR(web_users_new));
    put_html(q, "<table class=\"users\"><thead><tr><th>{}</th><th>{}</th><th>{}</th><th>{}</th>"
                "<th class=\"act\"></th></tr></thead><tbody>",
             TR(web_users_column_cid), TR(web_users_column_name), TR(web_users_column_email),
             TR(web_users_column_rating));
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
        put_rating(q, u->network_rating);
        buf_puts(b, "</td><td class=\"act\"><a href=\"/users/");
        buf_put_i64(b, u->cid);
        put_html(q, "\">{}</a></td></tr>", viewer_can_manage(&q->v, u) ? TR(web_users_edit) : TR(web_users_view));
    }
    if (q->n == 0)
        put_html(q, "<tr class=\"empty\"><td colspan=\"5\">{}</td></tr>", TR(web_users_none));
    buf_puts(b, "</tbody></table><p class=\"muted\">");
    put_textf(q, TNL(q->lang, web_users_total, q->total), q->total);
    buf_putc(b, ' ');
    pages = (q->total + LIST_PAGE - 1) / LIST_PAGE;
    if (q->page > 1)
        page_link(q, q->str2, q->page - 1, TR(web_users_previous));
    if (q->page < pages) {
        buf_putc(b, ' ');
        page_link(q, q->str2, q->page + 1, TR(web_users_next));
    }
    buf_puts(b, "</p>");
    page_end(q, NULL);
    send_page(q, 200);
}

/* Someone the viewer may look up but not change. */
static void user_view(wreq *q, const store_user *u)
{
    buf *b = &q->out;
    page_start(q, TR(web_user_view_title));
    buf_puts(b, "<h1>");
    put_textf(q, TL(q->lang, web_user_heading), u->cid);
    put_html(q, "</h1><dl class=\"card\"><dt>{}</dt><dd>", TR(web_user_name));
    html_put(b, u->first_name);
    buf_putc(b, ' ');
    html_put(b, u->last_name);
    put_html(q, "</dd><dt>{}</dt><dd>", TR(web_user_email));
    html_put(b, u->email[0] ? u->email : "—");
    put_html(q, "</dd><dt>{}</dt><dd>", TR(web_user_network_rating));
    put_rating(q, u->network_rating);
    put_html(q, "</dd></dl><p class=\"muted\">{}</p>", TR(web_user_view_only));
    page_end(q, NULL);
}

static void user_form(wreq *q, const store_user *u, int is_new)
{
    static const char *const account_page[2] = {"<a href=\"/account\">", "</a>"};
    buf *b = &q->out;
    page_start(q, is_new ? TR(web_user_new_title) : TR(web_user_edit_title));
    if (is_new) {
        put_html(q, "<h1>{}</h1><form method=\"post\" action=\"/users/new\" class=\"card\">", TR(web_user_new_title));
    } else {
        buf_puts(b, "<h1>");
        put_textf(q, TL(q->lang, web_user_heading), u->cid);
        buf_puts(b, "</h1><form method=\"post\" action=\"/users/");
        buf_put_i64(b, u->cid);
        buf_puts(b, "\" class=\"card\">");
    }
    csrf_field(b, &q->v);
    put_html(q, "<label>{} <input name=\"first_name\" maxlength=\"63\" value=\"", TR(web_user_first_name));
    html_put(b, u->first_name);
    put_html(q, "\"></label><label>{} <input name=\"last_name\" maxlength=\"63\" value=\"", TR(web_user_last_name));
    html_put(b, u->last_name);
    put_html(q, "\"></label><label>{} <input name=\"email\" type=\"email\" maxlength=\"127\" value=\"",
             TR(web_user_email));
    html_put(b, u->email);
    put_html(q, "\"></label><label>{} ", TR(web_user_network_rating));
    put_rating_select(q, "network_rating", u->network_rating, q->v.u.network_rating);
    put_html(q, "</label><label>{} <input name=\"pilot_rating\" inputmode=\"numeric\" value=\"",
             TR(web_user_pilot_rating));
    buf_put_i64(b, u->pilot_rating);
    buf_puts(b, "\"></label>");
    if (!is_new && u->cid == q->v.u.cid) {
        buf_puts(b, "<p class=\"muted\">");
        put_marked(q, account_page, TL(q->lang, web_user_own_password), MARK_1, MARK_2);
        buf_puts(b, "</p>");
    } else {
        put_html(q, "<label>{} <input name=\"password\" type=\"password\" autocomplete=\"new-password\" "
                    "minlength=\"8\" maxlength=\"72\"",
                 is_new ? TR(web_user_password) : TR(web_user_new_password));
        if (is_new)
            buf_puts(b, " required");
        buf_puts(b, "></label>");
    }
    put_html(q, "<button>{}</button></form>", is_new ? TR(web_user_create) : TR(web_user_save));
    if (!is_new) {
        buf_puts(b, "<form method=\"post\" action=\"/users/");
        buf_put_i64(b, u->cid);
        buf_puts(b, "/delete\" class=\"card danger-zone\">");
        csrf_field(b, &q->v);
        put_html(q, "<p>{}</p><label><input type=\"checkbox\" name=\"confirm\" value=\"yes\" required> {}</label>"
                    "<button class=\"danger\">{}</button></form>",
                 TR(web_user_delete_warning), TR(web_user_confirm), TR(web_user_delete));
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
        redirect_msg(q, "/users", TR(web_flash_no_such_user), NULL);
        return;
    }
    if (q->cid != 0 && !viewer_can_manage(&q->v, &q->user))
        user_view(q, &q->user);
    else
        user_form(q, &q->user, q->cid == 0);
    send_page(q, 200);
}

/* Read the user form into u; returns 0 or sets q->why. */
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
        q->why = TR(web_user_need_rating);
        return -1;
    }
    if (rating > q->v.u.network_rating) {
        q->why = TR(web_user_rating_too_high);
        return -1;
    }
    u->network_rating = rating;
    if (http_form_get(body, "pilot_rating", num, sizeof num) == 0 && num[0])
        slice_to_int(slice_cstr(num), 0, 255, &u->pilot_rating);
    http_form_get(body, "password", pw, sizeof pw);
    if (pw[0] && !is_new && u->cid == q->v.u.cid) {
        /* The Account page asks for the current password; a stolen session
         * must not be able to skip that here. */
        q->why = TR(web_user_own_password_refused);
        return -1;
    }
    if (pw[0] || is_new) {
        if (!password_ok(pw)) {
            q->why = TR(web_flash_password_length);
            return -1;
        }
        if (auth_hash_password(slice_cstr(pw), u->password_hash) != 0) {
            q->why = TR(web_user_hash_failed);
            return -1;
        }
        *pw_changed = 1;
    }
    return 0;
}

static void user_post_work(wreq *q)
{
    int pw_changed, rc;
    store_user was;
    if (!viewer_at_least(&q->v, FSD_RATING_SUPERVISOR))
        return;
    q->status = 0;
    if (q->cid == 0) {
        memset(&q->user, 0, sizeof q->user);
        if (read_user_form(q, &q->user, 1, &pw_changed) != 0)
            return;
        if (store_user_create(q->w->dep.d, &q->user) != 0) {
            q->why = TR(web_user_create_failed);
            return;
        }
        q->status = 1;
        return;
    }
    if (store_user_get(q->w->dep.d, q->cid, &q->user) != 0) {
        q->why = TR(web_flash_no_such_user);
        return;
    }
    if (!viewer_can_manage(&q->v, &q->user)) {
        q->why = TR(web_user_edit_refused);
        q->status = 2;
        return;
    }
    was = q->user;
    if (read_user_form(q, &q->user, 0, &pw_changed) != 0)
        return;
    if ((rc = account_save(q, &was, pw_changed)) != 0) {
        q->why = rc == ACCOUNT_REFUSED ? TR(web_user_edit_refused) : TR(web_user_save_failed);
        return;
    }
    q->status = 1;
}

static void user_post_finish(wreq *q)
{
    buf loc;
    if (!gate(q, FSD_RATING_SUPERVISOR))
        return;
    if (q->cid != 0 && q->user.cid == 0) {
        redirect_msg(q, "/users", TR(web_flash_no_such_user), NULL);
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
    account_gone(q);
    buf_init(&loc, 64);
    buf_puts(&loc, "/users/");
    buf_put_i64(&loc, q->user.cid);
    buf_putc(&loc, '\0');
    redirect_msg(q, loc.p, q->cid ? TR(web_flash_saved) : TR(web_flash_user_created), NULL);
    buf_free(&loc);
}

static void user_delete_work(wreq *q)
{
    char confirm[8];
    if (!viewer_at_least(&q->v, FSD_RATING_SUPERVISOR))
        return;
    q->status = 0;
    if (http_form_get(http_body(q->r), "confirm", confirm, sizeof confirm) != 0 || strcmp(confirm, "yes") != 0)
        q->why = TR(web_flash_confirm_delete);
    else if (q->cid == q->v.u.cid)
        q->why = TR(web_flash_delete_yourself);
    else if (store_user_get(q->w->dep.d, q->cid, &q->user) != 0)
        q->why = TR(web_flash_no_such_user);
    else if (!viewer_can_manage(&q->v, &q->user))
        q->why = TR(web_flash_delete_refused);
    else if (store_user_delete(q->w->dep.d, q->cid) != 0)
        q->why = TR(web_flash_delete_failed);
    else
        q->status = 1;
}

static void user_delete_finish(wreq *q)
{
    if (!gate(q, FSD_RATING_SUPERVISOR))
        return;
    if (q->status == 1) {
        q->gone_cid = q->cid;
        q->gone_epoch = (unsigned)q->user.token_epoch + ACCOUNT_DELETED_STEP;
        q->gone_why = V2SRV_ACCOUNT_DELETED;
        account_gone(q);
        redirect_msg(q, "/users", TR(web_flash_user_deleted), NULL);
    } else {
        redirect_msg(q, "/users", q->why, NULL);
    }
}

/* ---- settings ---- */

/* wrong: what to say of a value that setting_allowed refuses. */
static const struct {
    const char *key;
    text_ref label, help, wrong, too_long, not_stored;
} setting_fields[] = {
    {SETTINGS_KEY_IDENT, TR(web_settings_ident_label), TR(web_settings_ident_help),
     TR(web_settings_ident_wrong), TR(web_settings_ident_too_long), TR(web_settings_ident_not_stored)},
    {SETTINGS_KEY_HOSTNAME, TR(web_settings_hostname_label), TR(web_settings_hostname_help),
     TR(web_settings_hostname_wrong), TR(web_settings_hostname_too_long), TR(web_settings_hostname_not_stored)},
    {SETTINGS_KEY_LOCATION, TR(web_settings_location_label), TR(web_settings_location_help),
     TR(web_settings_location_wrong), TR(web_settings_location_too_long), TR(web_settings_location_not_stored)},
    {SETTINGS_KEY_BASE_URL, TR(web_settings_base_url_label), TR(web_settings_base_url_help),
     TR(web_settings_base_url_wrong), TR(web_settings_base_url_too_long), TR(web_settings_base_url_not_stored)},
    {SETTINGS_KEY_WELCOME, TR(web_settings_welcome_label), TR(web_settings_welcome_help),
     TR(web_settings_welcome_wrong), TR(web_settings_welcome_too_long), TR(web_settings_welcome_not_stored)},
};
#define N_SETTING_FIELDS (sizeof setting_fields / sizeof setting_fields[0])

/* What was typed, to show it again if something is wrong with it. Room for
 * more than a setting holds, or what is too long would look like left out. */
typedef struct {
    int have[N_SETTING_FIELDS];
    char v[N_SETTING_FIELDS][8192];
} settings_form;

/* ---- X-Plane's airports for the sweatbox (app/airports.h) ---- */

#define AIRPORTS_PATH "/settings/airports"
#define LICENCE_PATH "/licences/gpl-2.0.txt"

static void put_minute(wreq *q, long long t)
{
    char s[17];
    fs_utc_stamp(t, s); /* 20261229T180000Z */
    buf_put(&q->out, s, 4);
    buf_putc(&q->out, '-');
    buf_put(&q->out, s + 4, 2);
    buf_putc(&q->out, '-');
    buf_put(&q->out, s + 6, 2);
    buf_putc(&q->out, ' ');
    buf_put(&q->out, s + 9, 2);
    buf_putc(&q->out, ':');
    buf_put(&q->out, s + 11, 2);
    buf_puts(&q->out, " UTC");
}

/* The text to read before the button, with a link to it as a file. */
static void airports_licence_box(wreq *q)
{
    static const char *const link[2] = {"<a href=\"" LICENCE_PATH "\">", "</a>"};
    slice text = airports_licence();
    put_html(q, "<p>{}</p><p>", TR(web_airports_licence));
    put_marked(q, link, TL(q->lang, web_airports_read), MARK_1, MARK_2);
    buf_puts(&q->out, "</p><pre class=\"licence\" tabindex=\"0\" lang=\"en\">");
    html_put_n(&q->out, text.p, text.n);
    buf_puts(&q->out, "</pre>");
}

/* html: what is in the form, with one text or two. */
static void airports_form(wreq *q, const char *action, const char *html, text_ref one, text_ref two)
{
    buf_puts(&q->out, "<form method=\"post\" action=\"" AIRPORTS_PATH "\"><input type=\"hidden\" name=\"action\" value=\"");
    buf_puts(&q->out, action);
    buf_puts(&q->out, "\"><input type=\"hidden\" name=\"licence\" value=\"" AIRPORTS_LICENCE "\">");
    csrf_field(&q->out, &q->v);
    put_html(q, html, one, two);
    buf_puts(&q->out, "</form>");
}

/* Who accepted it, and when. */
static void airports_by(wreq *q, const airports_info *i)
{
    put_html(q, "<dt>{}</dt><dd>", TR(web_airports_accepted));
    if (i->by_setting)
        put_html(q, "{}", TR(web_airports_by_setting));
    else
        put_textf(q, TL(q->lang, web_airports_by), i->record.cid);
    if (i->record.at > 0) {
        buf_puts(&q->out, "<br>");
        put_minute(q, i->record.at);
    }
    buf_puts(&q->out, "</dd>");
}

/* The card on the page Settings, and alone on a page that looks again by itself while the data is on its way. */
static void airports_card(wreq *q, const airports_info *i)
{
    buf *b = &q->out;
    char why[256];
    unsigned mb = (unsigned)((i->size + 500000u) / 1000000u);
    airports_why(i, q->lang, why, sizeof why);
    put_html(q, "<section class=\"card\" id=\"airports\"><h2>{}</h2>", TR(web_airports_title));
    if (i->mode == AIRPORTS_NEVER) {
        put_html(q, "<p>{}</p></section>", TR(web_airports_never));
        return;
    }
    put_html(q, "<p>{}</p><p>", TR(web_airports_about));
    if (i->title[0] != '\0')
        put_textf(q, TL(q->lang, web_airports_data), i->title, i->date);
    else
        put_text(q, TR(web_airports_data_unknown));
    buf_puts(b, "</p>");
    if (i->state == AIRPORTS_OFF) {
        buf_puts(b, "<p>");
        if (i->own_file)
            put_text(q, TR(web_airports_file_waits));
        else
            put_textf(q, TL(q->lang, web_airports_download), mb, i->host);
        buf_puts(b, "</p>");
        airports_licence_box(q);
        airports_form(q, "accept", "<p><button>{}</button></p>",
                      i->own_file ? TR(web_airports_accept_file) : TR(web_airports_accept), NULL);
        buf_puts(b, "</section>");
        return;
    }
    buf_puts(b, "<dl>");
    put_html(q, "<dt>{}</dt><dd>", TR(web_airports_state));
    if (i->state == AIRPORTS_COMING) {
        put_textf(q, TL(q->lang, web_airports_coming), i->percent, mb);
        buf_puts(b, "<br><progress max=\"100\" value=\"");
        buf_put_i64(b, i->percent);
        buf_puts(b, "\"></progress>");
    } else if (i->state == AIRPORTS_FAILED) {
        put_html(q, "<strong class=\"stale\">{}</strong><br>", TR(web_airports_failed));
        html_put(b, why);
        if (!i->own_file && i->why != AIRPORTS_WHY_READ)
            put_html(q, " {}", TR(web_airports_tries_again));
    } else {
        put_textf(q, TNL(q->lang, web_airports_ready, i->airports), i->airports, mb);
        if (i->newer)
            put_html(q, "<br>{}", TR(web_airports_newer));
        if (i->newer && i->why != 0) {
            buf_puts(b, "<br>");
            html_put(b, why);
        }
    }
    buf_puts(b, "</dd>");
    if (i->own_file)
        put_html(q, "<dt>{}</dt><dd>{}</dd>", TR(web_airports_source), TR(web_airports_own_file));
    else {
        put_html(q, "<dt>{}</dt><dd>", TR(web_airports_source));
        html_put(b, i->host);
        buf_puts(b, "</dd>");
    }
    airports_by(q, i);
    buf_puts(b, "</dl>");
    {
        static const char *const link[2] = {"<a href=\"" LICENCE_PATH "\">", "</a>"};
        buf_puts(b, "<p>");
        put_marked(q, link, TL(q->lang, web_airports_licence_again), MARK_1, MARK_2);
        buf_puts(b, "</p>");
    }
    if (i->mode == AIRPORTS_ASK && !i->own_file && (i->state == AIRPORTS_FAILED || (i->newer && i->why != 0)))
        airports_form(q, "accept", "<p><button>{}</button></p>", TR(web_airports_try_again), NULL);
    if (i->mode == AIRPORTS_ASK && !i->own_file) {
        put_html(q, "<details><summary>{}</summary>", TR(web_airports_delete_title));
        put_html(q, "<p>{}</p>", TR(web_airports_delete_warning));
        airports_form(q, "delete",
                      "<label><input type=\"checkbox\" name=\"confirm\" value=\"yes\" required> {}</label>"
                      "<button class=\"danger\">{}</button>",
                      TR(web_airports_delete_confirm), TR(web_airports_delete));
        buf_puts(b, "</details>");
    }
    buf_puts(b, "</section>");
}

static void airports_finish(wreq *q)
{
    airports_info i;
    if (!gate(q, FSD_RATING_ADMINISTRATOR))
        return;
    if (q->w->dep.airports == NULL) {
        redirect_msg(q, "/settings", NULL, NULL);
        return;
    }
    airports_get(q->w->dep.airports, &i);
    q->refresh_s = i.state == AIRPORTS_COMING || (i.newer && i.why == 0) ? 3 : 0;
    page_start(q, TR(web_airports_title));
    airports_card(q, &i);
    put_html(q, "<p><a href=\"/settings\">{}</a></p>", TR(web_airports_back));
    page_end(q, NULL);
    send_page(q, 200);
}

static void airports_post_work(wreq *q)
{
    char action[16] = "", licence[16] = "", confirm[8] = "";
    airports_record r;
    airports *a = q->w->dep.airports;
    slice body = http_body(q->r);
    int accept;
    if (!viewer_at_least(&q->v, FSD_RATING_ADMINISTRATOR) || a == NULL || airports_setting(a) != AIRPORTS_ASK)
        return;
    (void)http_form_get(body, "action", action, sizeof action);
    (void)http_form_get(body, "licence", licence, sizeof licence);
    (void)http_form_get(body, "confirm", confirm, sizeof confirm);
    accept = strcmp(action, "accept") == 0 && strcmp(licence, AIRPORTS_LICENCE) == 0;
    if (!accept && (strcmp(action, "delete") != 0 || airports_own_file(a)))
        return;
    if (!accept && strcmp(confirm, "yes") != 0) {
        q->why = TR(web_flash_airports_confirm);
        return;
    }
    if (airports_record_write(q->w->dep.d, accept, q->v.u.cid, now_unix(), &r) != 0) {
        q->why = TR(web_flash_airports_not_saved);
        return;
    }
    if ((q->extra = malloc(sizeof r)) != NULL)
        memcpy(q->extra, &r, sizeof r);
    q->status = 1;
}

static void airports_post_finish(wreq *q)
{
    const airports_record *r = q->extra;
    if (!gate(q, FSD_RATING_ADMINISTRATOR))
        return;
    if (q->status == 1 && r != NULL) {
        airports_set_record(q->w->dep.airports, r);
        if (r->accepted)
            airports_again(q->w->dep.airports);
        redirect_msg(q, AIRPORTS_PATH, r->accepted ? TR(web_flash_airports_accepted) : TR(web_flash_airports_deleted), NULL);
        return;
    }
    redirect_msg(q, AIRPORTS_PATH, q->why, NULL);
}

static void settings_render(wreq *q, const settings_form *sf)
{
    buf *b = &q->out;
    settings_data sd;
    size_t i;
    settings_get(q->w->dep.s, &sd);
    page_start(q, TR(web_settings_title));
    put_html(q, "<h1>{}</h1><form method=\"post\" action=\"/settings\" class=\"card\">", TR(web_settings_title));
    csrf_field(b, &q->v);
    for (i = 0; i < N_SETTING_FIELDS; i++) {
        const char *key = setting_fields[i].key;
        size_t cap = 0;
        const char *v = settings_field(&sd, key, &cap);
        int area = strcmp(key, SETTINGS_KEY_WELCOME) == 0;
        if (sf != NULL && sf->have[i])
            v = sf->v[i];
        put_html(q, "<label>{}", setting_fields[i].label);
        buf_puts(b, area ? " <textarea rows=\"4\" name=\"" : " <input name=\"");
        buf_puts(b, key);
        buf_puts(b, "\" maxlength=\"");
        buf_put_u64(b, cap - 1u);
        buf_puts(b, area ? "\">" : "\" value=\"");
        html_put(b, v);
        put_html(q, area ? "</textarea><small>{}</small></label>" : "\"><small>{}</small></label>",
                 setting_fields[i].help);
    }
    put_html(q, "<button>{}</button></form>", TR(web_settings_save));
    if (q->w->dep.airports != NULL) {
        airports_info ai;
        airports_get(q->w->dep.airports, &ai);
        airports_card(q, &ai);
    }
    buf_puts(b, "<form method=\"post\" action=\"/settings/rotate\" class=\"card danger-zone\">");
    csrf_field(b, &q->v);
    put_html(q, "<p>{}</p><label><input type=\"checkbox\" name=\"confirm\" value=\"yes\" required> {}</label>"
                "<button class=\"danger\">{}</button></form>",
             TR(web_settings_rotate_warning), TR(web_settings_confirm), TR(web_settings_rotate));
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
        const char *key = setting_fields[i].key;
        text_ref why = NULL;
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
            why = setting_fields[i].too_long;
        else if (setting_allowed(key, v) != 0 ||
                 (v[strspn(v, " ")] == '\0' &&
                  (strcmp(key, SETTINGS_KEY_IDENT) == 0 || strcmp(key, SETTINGS_KEY_HOSTNAME) == 0)))
            why = setting_fields[i].wrong;
        if (q->why == NULL)
            q->why = why;
    }
    if (q->why != NULL)
        return;
    for (i = 0; i < N_SETTING_FIELDS; i++) {
        if (sf->have[i] && settings_set(q->w->dep.s, setting_fields[i].key, sf->v[i]) != 0) {
            q->why = setting_fields[i].not_stored;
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
        q->why = TR(web_flash_confirm_rotate);
        return;
    }
    if (settings_rotate_secret(q->w->dep.s) == 0) {
        store_session_purge(q->w->dep.d, 1LL << 62);
        q->status = 1;
    } else {
        q->why = TR(web_flash_rotate_failed);
    }
}

static void settings_post_finish(wreq *q)
{
    if (!gate(q, FSD_RATING_ADMINISTRATOR))
        return;
    if (slice_eq_cstr(http_path(q->r), "/settings/rotate")) {
        redirect_msg(q, q->status == 1 ? "/login" : "/settings",
                     q->status == 1 ? TR(web_flash_secret_rotated) : q->why, NULL);
    } else if (q->status == 1) {
        redirect_msg(q, "/settings", TR(web_flash_saved), NULL);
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
    static const char *const header[2] = {"<code>Authorization: Bearer …</code>", NULL};
    buf *b = &q->out;
    int i;
    page_start(q, TR(web_tokens_title));
    put_html(q, "<h1>{}</h1><p class=\"muted\">", TR(web_tokens_title));
    put_marked(q, header, TL(q->lang, web_tokens_about), MARK_1);
    buf_puts(b, "</p>");
    if (new_token) {
        put_html(q, "<div class=\"card\"><p>{}</p><code class=\"token\">", TR(web_tokens_copy_now));
        html_put(b, new_token);
        buf_puts(b, "</code></div>");
    }
    put_html(q, "<table class=\"tokens\"><thead><tr><th>{}</th><th>{}</th><th>{}</th><th>{}</th>"
                "<th class=\"act\"></th></tr></thead><tbody>",
             TR(web_tokens_column_name), TR(web_tokens_column_created), TR(web_tokens_column_expires),
             TR(web_tokens_column_last_used));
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
            put_text(q, TR(web_tokens_never_expires));
        buf_puts(b, "</td><td>");
        if (t->last_used_at)
            put_rfc3339(b, t->last_used_at);
        else
            put_text(q, TR(web_tokens_never_used));
        buf_puts(b, "</td><td class=\"act\"><form method=\"post\" class=\"inline\" action=\"/tokens/");
        buf_put_i64(b, t->id);
        buf_puts(b, "/delete\">");
        csrf_field(b, &q->v);
        put_html(q, "<button class=\"danger\">{}</button></form></td></tr>", TR(web_tokens_revoke));
    }
    if (q->n == 0)
        put_html(q, "<tr class=\"empty\"><td colspan=\"5\">{}</td></tr>", TR(web_tokens_none));
    buf_puts(b, "</tbody></table><form method=\"post\" action=\"/tokens\" class=\"card row\">");
    csrf_field(b, &q->v);
    put_html(q, "<input name=\"name\" placeholder=\"{}\" required maxlength=\"60\">"
                "<input name=\"days\" placeholder=\"{}\" inputmode=\"numeric\"><button>{}</button></form>",
             TR(web_tokens_name_hint), TR(web_tokens_days_hint), TR(web_tokens_create));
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
        q->why = TR(web_tokens_need_name);
    } else if (store_token_count(q->w->dep.d, q->v.u.cid, &q->n) != 0 || q->n >= MAX_TOKENS_PER_USER) {
        q->why = TR(web_tokens_limit);
    } else {
        http_form_get(http_body(q->r), "days", days_s, sizeof days_s);
        if (days_s[0] && slice_to_int(slice_cstr(days_s), 1, 3650, &days) != 0) {
            q->why = TR(web_tokens_bad_days);
        } else if (auth_api_token_create_for(q->w->dep.a, &q->v.u, name, days ? now_unix() + days * 86400LL : 0,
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
    redirect_msg(q, "/tokens", q->status ? TR(web_flash_token_revoked) : TR(web_flash_no_such_token), NULL);
}

/* ---- account ---- */

static void account_finish(wreq *q)
{
    buf *b = &q->out;
    if (!gate(q, FSD_RATING_INACTIVE))
        return;
    page_start(q, TR(web_account_title));
    buf_puts(b, "<h1>");
    html_put(b, q->v.u.first_name);
    buf_putc(b, ' ');
    html_put(b, q->v.u.last_name);
    put_html(q, "</h1><dl class=\"card\"><dt>{}</dt><dd>", TR(web_account_cid));
    buf_put_i64(b, q->v.u.cid);
    put_html(q, "</dd><dt>{}</dt><dd>", TR(web_account_network_rating));
    put_rating(q, q->v.u.network_rating);
    put_html(q, "</dd><dt>{}</dt><dd>", TR(web_account_email));
    html_put(b, q->v.u.email[0] ? q->v.u.email : "—");
    put_html(q, "</dd></dl><form method=\"post\" action=\"/account/password\" class=\"card\"><h2>{}</h2>",
             TR(web_account_change_heading));
    csrf_field(b, &q->v);
    put_html(q, "<label>{} <input name=\"current\" type=\"password\" autocomplete=\"current-password\" "
                "required></label><label>{} <input name=\"password\" type=\"password\" "
                "autocomplete=\"new-password\" minlength=\"8\" maxlength=\"72\" required></label>"
                "<button>{}</button></form>",
             TR(web_account_current_password), TR(web_account_new_password), TR(web_account_change));
    if (TEXT_LANGS > 1) {
        int i;
        put_html(q, "<form method=\"post\" action=\"/language\" class=\"card\"><h2>{}</h2>", TR(web_language_title));
        csrf_field(b, &q->v);
        put_html(q, "<input type=\"hidden\" name=\"back\" value=\"/account\"><label>{} <select name=\"language\">"
                    "<option value=\"\">", TR(web_language_label));
        put_browser_choice(q);
        buf_puts(b, "</option>");
        for (i = 0; i < TEXT_LANGS; i++) {
            buf_puts(b, "<option value=\"");
            html_put(b, text_langs[i].tag);
            buf_puts(b, "\" lang=\"");
            html_put(b, text_langs[i].tag);
            buf_puts(b, q->lang_kept && i == q->lang ? "\" selected>" : "\">");
            html_put(b, text_langs[i].name);
            buf_puts(b, "</option>");
        }
        put_html(q, "</select><small>{}</small></label><button>{}</button></form>", TR(web_language_about),
                 TR(web_language_save));
    }
    page_end(q, NULL);
    send_page(q, 200);
}

/* ---- the language of the website ---- */

/* A page of ours to go back to: a path, never another site's address. */
static int own_path(const char *s)
{
    size_t i;
    if (s[0] != '/' || s[1] == '/')
        return 0;
    for (i = 0; s[i]; i++)
        if (s[i] <= ' ' || s[i] > '~' || s[i] == '\\')
            return 0;
    return 1;
}

/* q->str2: the tag to keep ("" = the browser's); q->status 1: it is one of
 * ours, 2: and the account has it. */
static void language_work(wreq *q)
{
    if (q->why != NULL)
        return;
    if (http_form_get(http_body(q->r), "language", q->str2, STORE_LANGUAGE_MAX) != 0)
        return;
    if (q->str2[0] != '\0') {
        text_lang l = text_lang_find(q->str2);
        if (l < 0)
            return;
        language_tag(l, q->str2);
    }
    q->status = 1;
    if (q->v.authed && store_language_set(q->w->dep.d, q->v.u.cid, q->str2) == 0)
        q->status = 2;
}

static void language_finish(wreq *q)
{
    buf h;
    char back[1024];
    text_ref msg = q->why;
    if (http_form_get(http_body(q->r), "back", back, sizeof back) != 0 || !own_path(back))
        memcpy(back, "/", 2);
    if (q->status == 0) { /* the form expired, or it is not from our page */
        redirect_msg(q, back, msg, NULL);
        return;
    }
    if (q->status == 2 && q->w->dep.v2 != NULL)
        v2srv_account_language(q->w->dep.v2, q->v.u.cid, q->str2);
    if (q->v.authed && q->status != 2)
        msg = TR(web_flash_language_not_kept);
    else if (strcmp(back, "/account") == 0)
        msg = TR(web_flash_language_saved);
    buf_init(&h, 512);
    buf_puts(&h, "Set-Cookie: " LANGUAGE_COOKIE "=");
    buf_puts(&h, q->str2);
    buf_puts(&h, "; Path=/; HttpOnly; SameSite=Lax; Max-Age=");
    buf_puts(&h, q->str2[0] ? "31536000" : "0");
    put_secure(q, &h);
    buf_puts(&h, "\r\n");
    buf_putc(&h, '\0');
    redirect_msg(q, back, msg, h.err ? NULL : h.p);
    buf_free(&h);
}

static void password_work(wreq *q)
{
    char cur[256], pw[256], hash[STORE_HASH_MAX];
    store_user u, now;
    int rc;
    if (!q->v.authed)
        return;
    if (http_form_get(http_body(q->r), "current", cur, sizeof cur) != 0 ||
        http_form_get(http_body(q->r), "password", pw, sizeof pw) != 0) {
        q->why = TR(web_flash_both_fields);
    } else if (!password_ok(pw)) {
        q->why = TR(web_flash_password_length);
    } else if ((rc = web_password(q, q->v.u.cid, cur, 0, &u)) != 0) {
        q->why = rc == AUTH_NO_ANSWER || store_unavailable(q->w->dep.d) != NULL ? TR(web_flash_password_not_saved)
                                                                                : TR(web_flash_password_wrong);
    } else if (auth_hash_password(slice_cstr(pw), hash) != 0) {
        q->why = TR(web_flash_password_not_saved);
    } else if (store_user_get(q->w->dep.d, u.cid, &now) != 0 || now.token_epoch != u.token_epoch ||
               strcmp(now.password_hash, u.password_hash) != 0) {
        /* An administrator suspended the account or gave it another password
         * while this one was hashed: theirs holds. */
        q->why = TR(web_flash_password_not_saved);
    } else if (memcpy(now.password_hash, hash, sizeof hash), u = now, u.token_epoch++,
               store_user_update(q->w->dep.d, &u) != 0) {
        q->why = TR(web_flash_password_not_saved);
    } else {
        /* Sign out everywhere else; API tokens go too. */
        auth_revoke_sessions(q->w->dep.a, u.cid, q->v.via_session ? q->v.sid_hash : NULL, 1);
        q->gone_cid = u.cid;
        q->gone_epoch = (unsigned)u.token_epoch;
        q->gone_why = V2SRV_ACCOUNT_PASSWORD;
        q->status = 1;
    }
}

static void password_finish(wreq *q)
{
    if (!gate(q, FSD_RATING_INACTIVE))
        return;
    account_gone(q);
    redirect_msg(q, "/account", q->status == 1 ? TR(web_flash_password_changed) : q->why, NULL);
}

/* Who is signed in is known now, and with that whose password is tried. */
static void password_asked(wreq *q)
{
    int cid = q->v.u.cid;
    if (!gate(q, FSD_RATING_INACTIVE))
        return;
    memset(&q->v, 0, sizeof q->v); /* looked up again with the check */
    ask_password(q, cid, password_work, password_finish);
}

/* ---- flight plans (own, prefiled) ---- */

static const text_ref plan_labels[WEB_PLAN_FIELDS] = {
    TR(web_plans_rules), TR(web_plans_aircraft), TR(web_plans_cruise_tas), TR(web_plans_departure),
    TR(web_plans_departure_time), TR(web_plans_actual_departure), TR(web_plans_altitude), TR(web_plans_arrival),
    TR(web_plans_enroute_hours), TR(web_plans_enroute_minutes), TR(web_plans_fuel_hours), TR(web_plans_fuel_minutes),
    TR(web_plans_alternate), TR(web_plans_remarks), TR(web_plans_route)};

static void plans_work(wreq *q)
{
    if (q->v.authed && q->w->dep.fp_relink_s > 0)
        q->rc = web_plans_load(q);
}

static void plans_render(wreq *q, const char *const form[WEB_PLAN_FIELDS + 1])
{
    buf *b = &q->out;
    int i, k;
    page_start(q, TR(web_plans_title));
    put_html(q, "<h1>{}</h1>", TR(web_plans_title));
    if (q->w->dep.fp_relink_s <= 0) {
        put_html(q, "<p class=\"muted\">{}</p>", TR(web_plans_kept_by_core));
        page_end(q, NULL);
        return;
    }
    buf_puts(b, "<p class=\"muted\">");
    put_textf(q, TL(q->lang, web_plans_about), q->w->dep.fp_relink_s / 3600);
    put_html(q, "</p><table class=\"plans\"><thead><tr><th>{}</th><th>{}</th><th>{}</th><th>{}</th>"
                "<th class=\"act\"></th></tr></thead><tbody>",
             TR(web_plans_column_callsign), TR(web_plans_column_route), TR(web_plans_column_updated),
             TR(web_plans_column_relinks_until));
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
        put_html(q, "\"><button class=\"danger\">{}</button></form></td></tr>", TR(web_plans_delete));
    }
    if (q->n == 0)
        put_html(q, "<tr class=\"empty\"><td colspan=\"5\">{}</td></tr>", TR(web_plans_none));
    put_html(q, "</tbody></table><form method=\"post\" action=\"/flightplans\" class=\"card\"><h2>{}</h2>",
             TR(web_plans_prefile));
    csrf_field(b, &q->v);
    put_html(q, "<label>{} <input name=\"callsign\" required maxlength=\"10\" value=\"", TR(web_plans_callsign));
    html_put(b, form ? form[0] : "");
    buf_puts(b, "\"></label>");
    for (k = 0; k < WEB_PLAN_FIELDS; k++) {
        put_html(q, "<label>{} <input name=\"", plan_labels[k]);
        buf_puts(b, web_plan_names[k]);
        buf_puts(b, "\" value=\"");
        html_put(b, form ? form[k + 1] : "");
        buf_puts(b, k == 3 || k == 7 ? "\" required></label>" : "\"></label>");
    }
    put_html(q, "<button>{}</button></form>", TR(web_plans_save));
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
    const char *f[WEB_PLAN_FIELDS];
    text_ref why = NULL;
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
        q->why = why;
    } else if (web_plans_load(q) != 0) {
        q->why = TR(web_plans_save_failed);
    } else {
        for (i = 0; i < q->n; i++)
            have |= strcmp(q->fps[i].callsign, pf->v[0]) == 0;
        fp.cid = q->v.u.cid;
        memcpy(fp.callsign, pf->v[0], strlen(pf->v[0]) + 1);
        if (!have && q->n >= WEB_PLANS_PER_ACCOUNT)
            q->why = TR(web_plans_limit);
        else if (store_fp_put(q->w->dep.d, &fp, now_unix()) != 0)
            q->why = TR(web_plans_save_failed);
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
        redirect_msg(q, "/flightplans", q->status == 1 ? TR(web_flash_plan_saved) : NULL, NULL);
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
    redirect_msg(q, "/flightplans", q->status ? TR(web_flash_plan_deleted) : TR(web_flash_no_such_plan), NULL);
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
        respond_text(r, 403, NOSNIFF, TL(request_lang(r, NULL), web_plain_cross_site));
        return 1;
    }

    if (get && slice_eq_cstr(p, "/"))
        return start(w, r, NULL, overview_finish, 0);
    if (get && slice_eq_cstr(p, "/login"))
        return start(w, r, NULL, login_get_finish, 0);
    if (post && slice_eq_cstr(p, "/login")) {
        start_password_job(w, r, login_post_cid(r), login_post_work, login_post_finish, NULL);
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
    if (get && slice_eq_cstr(p, AIRPORTS_PATH))
        return start(w, r, NULL, airports_finish, 0);
    if (post && slice_eq_cstr(p, AIRPORTS_PATH))
        return start(w, r, airports_post_work, airports_post_finish, 0);
    if (get && slice_eq_cstr(p, LICENCE_PATH)) {
        slice text = airports_licence();
        http_respond(r, 200, "text/plain; charset=utf-8", "Cache-Control: public, max-age=86400\r\n" NOSNIFF, text.p, text.n);
        return 1;
    }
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
    if (post && slice_eq_cstr(p, "/language"))
        return start(w, r, language_work, language_finish, 0);
    if (get && slice_eq_cstr(p, "/account"))
        return start(w, r, NULL, account_finish, 0);
    if (post && slice_eq_cstr(p, "/account/password"))
        return start(w, r, NULL, password_asked, 0);
    if (get && !slice_has_prefix(p, "/api/") && wants_html(r)) {
        pages_note(w, r, 404, TR(web_note_not_found_title), TR(web_note_not_found));
        return 1;
    }
    return 0;
}

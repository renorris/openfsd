/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The loopback browser views use the signed-in display's shared records
 * and the same commands as the other displays. No second session. */
#include "nas/internal.h"

#include <math.h>
#include <string.h>

#include "core/json.h"
#include "crypto/aead.h"
#include "nas_browser.h"

static const char headers[] =
    "Cache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nX-Content-Type-Options: nosniff\r\n"
    "Content-Security-Policy: default-src 'none'; script-src 'self'; style-src 'unsafe-inline'; "
    "connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'\r\n";

static void reply(http_req *r, int code, const char *text)
{
    http_respond(r, code, "text/plain; charset=utf-8", headers, text, strlen(text));
}

static slice value(const nas_frec *rec) { return slice_make((const char *)rec->val, rec->len); }

static void strip_row(nas *e, buf *b, const nas_frec *rec)
{
    nas_strip_item item;
    nas_strip_loc loc;
    uint32_t i;
    if (nas_read_strip_rec(value(rec), rec->key, &item, &loc) != 0 || !isfinite(loc.order))
        return;
    buf_puts(b, ",{\"strip\":");
    json_put_string(b, item.id);
    buf_puts(b, ",\"facility\":");
    json_put_string(b, rec->fac);
    buf_puts(b, ",\"flight\":");
    json_put_string(b, item.aircraft_id);
    if (item.aircraft_id[0] && nas_find_name(e, item.aircraft_id) == NULL)
        buf_puts(b, ",\"away\":true");
    buf_puts(b, ",\"bay\":");
    json_put_string(b, loc.bay);
    buf_puts(b, ",\"rack\":");
    buf_put_i64(b, loc.rack);
    buf_puts(b, ",\"order\":");
    buf_put_fixed(b, loc.order, 8);
    buf_puts(b, ",\"type\":");
    buf_put_i64(b, item.type);
    buf_puts(b, item.offset ? ",\"offset\":true" : ",\"offset\":false");
    buf_puts(b, ",\"fields\":[");
    for (i = 0; i < item.nfields; i++) {
        if (i)
            buf_putc(b, ',');
        json_put_string(b, item.field[i]);
    }
    buf_puts(b, "]}");
}

static void flight_row(nas *e, buf *b, const nas_frec *rec)
{
    nas_tdlsrec t;
    const nas_plan *p = nas_plan_by_label(e, rec->key);
    size_t i;
    v2_msg m;
    if (nas_read_tdlsrec(value(rec), &t) != 0 || t.state == NAS_TDLS_DONE || t.dumped)
        return;
    buf_puts(b, ",{\"aid\":");
    json_put_string(b, rec->key);
    if (p != NULL) {
        const nas_artcc *a = &e->artcc[e->artcc_i];
        for (i = 0; i < a->nfac; i++)
            if (a->fac[i].has_tdls && nas_same_airport(e, p->dep, a->fac[i].id)) {
                buf_puts(b, ",\"airport\":");
                json_put_string(b, a->fac[i].id);
                break;
            }
        buf_puts(b, ",\"dep\":");
        json_put_string(b, p->dep);
        buf_puts(b, ",\"dest\":");
        json_put_string(b, p->dest);
        buf_puts(b, ",\"cid\":");
        json_put_string(b, p->ecid);
        if (v2_msg_decode(slice_make((const char *)p->msg, p->len), &m) == V2_MSG_OK && m.type == V2_MSG_FLIGHT_PLAN) {
            buf_puts(b, ",\"route\":");
            json_put_string_n(b, m.u.fp.plan.route.p, m.u.fp.plan.route.n);
        }
    }
    if (t.state == NAS_TDLS_PDC) {
        buf_puts(b, ",\"sent\":");
        json_put_string(b, t.text);
        buf_puts(b, ",\"by\":");
        json_put_string(b, t.sent_by_label);
    }
    buf_puts(b, ",\"picks\":[");
    for (i = 0; i < t.npick; i++) {
        if (i)
            buf_putc(b, ',');
        buf_putc(b, '[');
        json_put_string(b, t.pick[i].opc_id);
        buf_putc(b, ',');
        json_put_string(b, t.pick[i].sid);
        buf_putc(b, ',');
        json_put_string(b, t.pick[i].trans);
        buf_putc(b, ']');
    }
    buf_puts(b, "]}");
}

static void config_row(buf *b, const nas_frec *rec)
{
    char opc[NAS_ID_MAX + 1], freq[9];
    mp_reader rd;
    uint32_t n;
    mp_reader_init(&rd, rec->val, rec->len);
    if (mp_read_array(&rd, &n) || n < 2 || mp_read_cstr(&rd, opc, sizeof opc) || mp_read_cstr(&rd, freq, sizeof freq))
        return;
    buf_puts(b, ",{\"config\":");
    json_put_string(b, rec->key);
    buf_puts(b, ",\"opc\":");
    json_put_string(b, opc);
    buf_puts(b, ",\"freq\":");
    json_put_string(b, freq);
    buf_putc(b, '}');
}

static void state(nas *e, http_req *r, const nas_artcc *a)
{
    buf b;
    size_t i;
    buf_init(&b, 4u << 20);
    buf_puts(&b, "[{\"artcc\":");
    json_put_string(&b, a->id);
    buf_puts(&b, ",\"position\":");
    json_put_string(&b, e->callsign);
    buf_puts(&b, ",\"facility\":");
    json_put_string(&b, a->fac[e->fac_i].id);
    buf_puts(&b, ",\"hz\":");
    buf_put_u64(&b, e->pos->freq_hz);
    if (!e->active || strcmp(e->role, "Observer") == 0)
        buf_puts(&b, ",\"readonly\":true");
    buf_puts(&b, ",\"staffed\":[");
    json_put_string(&b, a->fac[e->fac_i].id);
    for (i = 0; i < e->ps.n; i++) {
        const nas_posrec *x = &e->ps.e[i].r;
        uint8_t j;
        if (!x->active || x->role == NAS_ROLE_OBSERVER)
            continue;
        for (j = 0; j < x->npos; j++)
            if (x->pos[j].primary || x->pos[j].active) {
                buf_putc(&b, ',');
                json_put_string(&b, x->pos[j].facility);
            }
    }
    buf_puts(&b, "]}");
    for (i = 0; i < nas_frec_count(e) && !b.err; i++) {
        const nas_frec *rec = nas_frec_at(e, i);
        if (rec->stale)
            continue;
        if (rec->kind == NAS_FK_STRIP)
            strip_row(e, &b, rec);
        else if (strcmp(rec->fac, a->id) == 0) {
            if (rec->kind == NAS_FK_TDLS && rec->writer == 0)
                flight_row(e, &b, rec);
            if (rec->kind == NAS_FK_TDLS_CONFIG)
                config_row(&b, rec);
        }
    }
    buf_putc(&b, ']');
    if (b.err)
        reply(r, 503, "Too many records for one view.");
    else
        http_respond_buf(r, 200, "application/json", headers, &b);
    buf_free(&b);
}

/* Convert bounded arrays of form values for the existing command readers. */
static int encode_arg(buf *b, const json_tok *t, int i, int depth)
{
    int j;
    char text[161];
    int64_t num;
    if (depth > 4)
        return -1;
    switch (t[i].kind) {
    case JSON_ARRAY:
        mp_array(b, (uint32_t)t[i].size);
        for (j = i + 1; j < t[i].end; j = t[j].end)
            if (encode_arg(b, t, j, depth + 1))
                return -1;
        break;
    case JSON_STRING:
        if (json_string(&t[i], text, sizeof text))
            return -1;
        mp_str(b, text);
        break;
    case JSON_NUMBER:
        if (json_int(&t[i], -1, 100000, &num))
            return -1;
        mp_int(b, num);
        break;
    case JSON_NULL: mp_nil(b); break;
    case JSON_TRUE: case JSON_FALSE: mp_bool(b, t[i].kind == JSON_TRUE); break;
    default: return -1;
    }
    return b->err ? -1 : 0;
}

static const char *action(nas *e, const nas_artcc *a, slice body, buf *args)
{
    json_tok t[64];
    char op[16], id[NAS_ID_MAX + 1];
    int i, fi;
    mp_reader rd;
    if (!e->active || strcmp(e->role, "Observer") == 0)
        return "This position is read only.";
    if (body.n > 16384 || json_parse(body, t, 64) < 3 || t[0].kind != JSON_ARRAY || t[0].size < 2 ||
        json_string(&t[1], op, sizeof op))
        return "Invalid action.";
    for (i = 2; i < t[0].end; i = t[i].end)
        if (encode_arg(args, t, i, 0))
            return "Invalid field.";
    mp_reader_init(&rd, args->p, args->len);
    if (strcmp(op, "config") == 0) {
        char opc[NAS_ID_MAX + 1], freq[9];
        uint32_t n;
        size_t start;
        if (mp_read_cstr(&rd, id, sizeof id) || (fi = nas_artcc_facility(a, id)) < 0 || !a->fac[fi].has_tdls)
            return "Unknown departure facility.";
        start = rd.off;
        if (mp_read_array(&rd, &n) || n != 2 || mp_read_cstr(&rd, opc, sizeof opc) ||
            mp_read_cstr(&rd, freq, sizeof freq) || !mp_at_end(&rd) || strspn(freq, "0123456789.") != strlen(freq))
            return "Invalid configuration.";
        return nas_frec_put(e, a->id, NAS_FK_TDLS_CONFIG, id, 0, args->p + start, args->len - start) == 0 ?
            NULL : "Could not store the configuration.";
    }
    if (strcmp(op, "send") == 0 || strcmp(op, "dump") == 0) {
        nas_tdlsrec flight;
        const nas_frec *rec;
        if (json_string(&t[2], id, sizeof id) ||
            (rec = nas_frec_get(e, a->id, NAS_FK_TDLS, id)) == NULL ||
            rec->writer != 0 || nas_read_tdlsrec(value(rec), &flight) || flight.state != NAS_TDLS_DCL || flight.dumped)
            return "Flight is no longer on the departure list.";
        return nas_browser_tdls(e, op, &rd);
    }
    return nas_browser_strip(e, op, &rd);
}

void nas_browser(nas *e, http_req *r)
{
    slice p = http_path(r), auth = http_header(r, "X-Display-Key");
    int get = slice_eq_cstr(http_method(r), "GET");
    if (get && (slice_eq_cstr(p, "/display/strips") || slice_eq_cstr(p, "/display/tdls"))) {
        http_respond(r, 200, "text/html; charset=utf-8", headers, NAS_PAGE, NAS_PAGE_LEN);
    } else if (get && slice_eq_cstr(p, "/display/browser.js")) {
        http_respond(r, 200, "text/javascript; charset=utf-8", headers, NAS_SCRIPT, NAS_SCRIPT_LEN);
    } else if (auth.n != sizeof e->browser_key - 1u || !crypto_ct_equal(e->browser_key, auth.p, auth.n)) {
        reply(r, 403, "Open the display from the current session.");
    } else if (e->state != NAS_S_ONLINE || e->owner == NULL || !e->pos || e->fac_i < 0 || e->artcc_i < 0 ||
               e->link_down || !(v2c_server_caps(e->c) & V2_CAP_FACILITY_DATA)) {
        reply(r, 409, "Waiting for a connected facility session.");
    } else if (get && slice_eq_cstr(p, "/display/state")) {
        state(e, r, &e->artcc[e->artcc_i]);
    } else if (slice_eq_cstr(http_method(r), "POST") && slice_eq_cstr(p, "/display/action")) {
        buf args;
        const char *error;
        buf_init(&args, 8192);
        error = action(e, &e->artcc[e->artcc_i], http_body(r), &args);
        reply(r, error ? 400 : 200, error ? error : "OK");
        buf_free(&args);
    } else {
        reply(r, 404, "Unknown display.");
    }
}

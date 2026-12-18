/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The nas engine's HTTP side: the documents the client loads at startup,
 * sign-in, METARs over v2, and the hub's negotiate and upgrade. */
#include "nas/internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/json.h"
#include "core/log.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "atc/demo.h"
#include "nas/files.h"
#include "net/fs.h"

#define TOKEN_LIFE_MS (30LL * 60 * 1000)
#define NEG_LIFE_MS (60LL * 1000)
#define METAR_WAIT_MS 4000

static void respond_json(http_req *r, int status, buf *b)
{
    if (b->err) {
        http_respond(r, 500, "text/plain", NULL, "", 0);
        return;
    }
    http_respond_buf(r, status, "application/json; charset=utf-8", NULL, b);
}

static void not_found(http_req *r) { http_respond(r, 404, "text/plain", NULL, "Not found", 9); }

static void base_url(const nas *e, buf *b)
{
    buf_puts(b, "http://");
    buf_puts(b, e->host);
    buf_putc(b, ':');
    buf_put_u64(b, (uint64_t)e->port);
}

/* A key and a URL under this server. */
static void put_url(const nas *e, buf *b, const char *key, const char *path, int comma)
{
    buf u;
    buf_init(&u, 512);
    base_url(e, &u);
    buf_puts(&u, path);
    buf_putc(&u, '\0');
    if (comma)
        buf_putc(b, ',');
    json_put_string(b, key);
    buf_putc(b, ':');
    json_put_string(b, u.p);
    buf_free(&u);
}

/* The configuration document: every other URL points back here. NavData's
 * serial follows its file (a newer file is fetched again); the others are
 * 1 (fetched once, on the client's first start). */
/* A data file's time as a serial (seconds since 2020), for documents read
 * from the data directory each time; 1 for the built-in ones. */
static long long file_serial(const nas *e, const char *file)
{
    char path[1024];
    long long mt = 0;
    if (e->data_dir == NULL || e->ac_builtin || !nas_sync_has(e, file))
        return 1;
    nas_cat(path, sizeof path, e->data_dir, "/", file, (const char *)NULL);
    if ((mt = nas_sync_time(e, file)) <= 0 && fs_mtime(path, &mt) != 0)
        return 1;
    if (mt <= 1577836800LL)
        return 1;
    return mt - 1577836800LL;
}

static void configuration(nas *e, http_req *r)
{
    buf b, hub;
    buf_init(&b, 1u << 16);
    buf_init(&hub, 512);
    base_url(e, &hub);
    buf_puts(&hub, "/hubs/client");
    buf_putc(&hub, '\0');
    buf_putc(&b, '{');
    put_url(e, &b, "dataApiBaseUrl", "/api", 0);
    put_url(e, &b, "vatsimStatusUrl", "/status.json", 1);
    put_url(e, &b, "aliasesBaseUrl", "/aliases", 1);
    put_url(e, &b, "videoMapBaseUrl", "/videomaps", 1);
    put_url(e, &b, "towerCabImagesBaseUrl", "/towercab", 1);
    buf_puts(&b, ",\"aircraftSpecsSerial\":");
    buf_put_u64(&b, (uint64_t)file_serial(e, "AircraftSpecs.json"));
    put_url(e, &b, "aircraftSpecsUrl", "/AircraftSpecs.json", 1);
    buf_puts(&b, ",\"aircraftCwtSerial\":");
    buf_put_u64(&b, (uint64_t)file_serial(e, "AircraftCwt.json"));
    put_url(e, &b, "aircraftCwtUrl", "/AircraftCwt.json", 1);
    buf_puts(&b, ",\"navDataSerial\":");
    buf_put_u64(&b, (uint64_t)e->nav_serial);
    put_url(e, &b, "navDataUrl", "/NavData.dat", 1);
    buf_puts(&b, ",\"environments\":[{\"name\":\"openfsd\",\"clientHubUrl\":");
    json_put_string(&b, hub.p);
    buf_puts(&b, ",\"apiBaseUrl\":\"\",\"isDisabled\":false,\"isSweatbox\":false}]}");
    respond_json(r, 200, &b);
    buf_free(&b);
    buf_free(&hub);
}

static void status_doc(nas *e, http_req *r)
{
    buf b;
    buf_init(&b, 4096);
    buf_puts(&b, "{\"metar\":[");
    {
        buf u;
        buf_init(&u, 512);
        base_url(e, &u);
        buf_puts(&u, "/metar");
        buf_putc(&u, '\0');
        json_put_string(&b, u.p);
        buf_free(&u);
    }
    buf_puts(&b, "]}");
    respond_json(r, 200, &b);
    buf_free(&b);
}

static void served_doc(const nas *e, const nas_artcc *a, buf *out, char updated[41]);

static void summaries(nas *e, http_req *r)
{
    buf b, d;
    size_t i;
    buf_init(&b, 1u << 20);
    buf_init(&d, 64u << 20);
    buf_putc(&b, '[');
    for (i = 0; i < e->nartcc; i++) {
        const nas_artcc *a = &e->artcc[i];
        if (i)
            buf_putc(&b, ',');
        buf_puts(&b, "{\"id\":");
        json_put_string(&b, a->id);
        buf_puts(&b, ",\"nasId\":");
        json_put_string(&b, a->nas_id);
        buf_puts(&b, ",\"name\":");
        json_put_string(&b, a->name);
        /* The client updates its copy when this is newer than the
         * document's own: the same value as the document it gets, so
         * only a new document (or a newer file it names) does. */
        {
            char upd[41];
            buf_reset(&d);
            served_doc(e, a, &d, upd);
            buf_puts(&b, ",\"lastUpdatedAt\":");
            json_put_string(&b, upd);
        }
        buf_puts(&b, ",\"eramDataLastUpdatedAt\":null}");
    }
    buf_putc(&b, ']');
    respond_json(r, 200, &b);
    buf_free(&b);
    buf_free(&d);
}

/* Path segments: ids are letters, digits, '-', '_' and '.' (not leading). */
static int safe_id(slice s, char *out, size_t cap)
{
    size_t i;
    if (s.n == 0 || s.n >= cap || s.p[0] == '.')
        return -1;
    for (i = 0; i < s.n; i++) {
        char c = s.p[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
              c == '.'))
            return -1;
    }
    memcpy(out, s.p, s.n);
    out[s.n] = '\0';
    return 0;
}

static const nas_artcc *artcc_by_id(const nas *e, const char *id)
{
    size_t i;
    for (i = 0; i < e->nartcc; i++)
        if (strcmp(e->artcc[i].id, id) == 0)
            return &e->artcc[i];
    return NULL;
}

/* A file from the data directory (rel: relative path built from safe
 * parts), or the built-in one. */
static int data_file(const nas *e, const char *rel, buf *out)
{
    char path[1024];
    FILE *f;
    char tmp[65536];
    size_t k;
    if (e->data_dir == NULL || !nas_sync_has(e, rel))
        return -1;
    nas_cat(path, sizeof path, e->data_dir, "/", rel, (const char *)NULL);
    f = fopen(path, "rb");
    if (f == NULL)
        return -1;
    while ((k = fread(tmp, 1, sizeof tmp, f)) > 0) {
        buf_put(out, tmp, k);
        if (out->err)
            break;
    }
    fclose(f);
    return out->err ? -1 : 0;
}

static long long rel_mtime(const nas *e, const char *rel)
{
    char path[1024];
    long long mt = 0;
    if (e->data_dir == NULL || !nas_sync_has(e, rel))
        return 0;
    if ((mt = nas_sync_time(e, rel)) > 0)
        return mt; /* the server's file: when this version was first seen */
    nas_cat(path, sizeof path, e->data_dir, "/", rel, (const char *)NULL);
    return fs_mtime(path, &mt) == 0 && mt > 0 ? mt : 0;
}

/* The ARTCC document as clients get it: its dates raised to the files it
 * names (files.h), so a changed document, aliases file or video map
 * reaches clients that have the old one. updated: its lastUpdatedAt. */
static void served_doc(const nas *e, const nas_artcc *a, buf *out, char updated[41])
{
    nas_doc_times t;
    const char **ids = NULL;
    long long *ts = NULL, upd = 0;
    char rel[256];
    size_t i, k = 0;
    memset(&t, 0, sizeof t);
    nas_cat(updated, 41, a->updated[0] ? a->updated : "2026-01-01T00:00:00Z", (const char *)NULL);
    if (e->data_dir == NULL) {
        buf_put(out, a->doc, a->doc_len);
        return;
    }
    t.doc_s = a->doc_mtime;
    nas_cat(rel, sizeof rel, "Aliases/", a->id, ".txt", (const char *)NULL);
    t.aliases_s = rel_mtime(e, rel);
    if (a->nvmap > 0) {
        ids = calloc(a->nvmap, sizeof *ids);
        ts = calloc(a->nvmap, sizeof *ts);
    }
    for (i = 0; ids != NULL && ts != NULL && i < a->nvmap; i++) {
        nas_cat(rel, sizeof rel, "VideoMaps/", a->id, "/", a->vmap[i], ".geojson", (const char *)NULL);
        if ((ts[k] = rel_mtime(e, rel)) > 0)
            ids[k++] = a->vmap[i];
    }
    t.maps = ids;
    t.maps_s = ts;
    t.nmaps = k;
    if (nas_doc_stamp(a->doc, a->doc_len, &t, out, &upd) == 0) {
        long long own = 0;
        if (nas_iso_parse(a->updated, strlen(a->updated), &own) != 0 || upd > own) {
            char iso[21];
            nas_iso_put(upd, iso);
            nas_cat(updated, 41, iso, (const char *)NULL);
        }
    }
    free(ids);
    free(ts);
}

static void serve_artcc(nas *e, http_req *r, slice rest)
{
    char id[NAS_ID_MAX + 1], upd[41];
    const nas_artcc *a;
    buf b;
    if (safe_id(rest, id, sizeof id) != 0 || (a = artcc_by_id(e, id)) == NULL) {
        not_found(r);
        return;
    }
    buf_init(&b, 64u << 20);
    served_doc(e, a, &b, upd);
    http_respond_buf(r, 200, "application/json; charset=utf-8", NULL, &b);
    buf_free(&b);
}

/* Tower cab images: TowerCabImages/<artcc>/<airport>-HighRes.jpg and
 * -LowRes.jpg of the data directory. The client places one by the corners
 * in its EXIF GPS tags, so an image without them is not served (it would
 * fail to load); 404 is "no image". A HEAD (or GET) with If-Modified-Since
 * gets 304 unless the file is newer: the client re-downloads on 200. */
static void serve_cab(nas *e, http_req *r, slice rest)
{
    const char *slash = memchr(rest.p, '/', rest.n);
    char artcc[NAS_ID_MAX + 1], file[NAS_ID_MAX + 16], rel[256], path[1024], when[30], hdr[64];
    nas_geo bl, tr;
    long long mt = 0, since = 0;
    slice ims;
    size_t fl;
    buf b;
    if (slash == NULL || e->data_dir == NULL ||
        safe_id(slice_make(rest.p, (size_t)(slash - rest.p)), artcc, sizeof artcc) != 0 ||
        safe_id(slice_drop(rest, (size_t)(slash - rest.p) + 1u), file, sizeof file) != 0 ||
        artcc_by_id(e, artcc) == NULL) {
        not_found(r);
        return;
    }
    fl = strlen(file);
    if (!((fl > 12 && strcmp(file + fl - 12, "-HighRes.jpg") == 0) ||
          (fl > 11 && strcmp(file + fl - 11, "-LowRes.jpg") == 0))) {
        not_found(r);
        return;
    }
    nas_cat(rel, sizeof rel, "TowerCabImages/", artcc, "/", file, (const char *)NULL);
    if (nas_sync_want(e, rel, r))
        return;
    nas_cat(path, sizeof path, e->data_dir, "/", rel, (const char *)NULL);
    if (!nas_sync_has(e, rel) || fs_mtime(path, &mt) != 0) {
        not_found(r);
        return;
    }
    nas_http_date_put(mt, when);
    nas_cat(hdr, sizeof hdr, "Last-Modified: ", when, "\r\n", (const char *)NULL);
    ims = http_header(r, "If-Modified-Since");
    if (ims.n > 0 && nas_http_date_parse(ims.p, ims.n, &since) == 0 && mt <= since) {
        http_respond(r, 304, NULL, hdr, NULL, 0);
        return;
    }
    buf_init(&b, 64u << 20);
    if (data_file(e, rel, &b) != 0) {
        buf_free(&b);
        not_found(r);
        return;
    }
    if (nas_cab_corners((const uint8_t *)b.p, b.len, &bl, &tr) != 0) {
        log_warn("nas: %s: no EXIF GPS corners (GPSLatitude/Longitude, GPSDestLatitude/Longitude): not served", path);
        buf_free(&b);
        not_found(r);
        return;
    }
    http_respond_buf(r, 200, "image/jpeg", hdr, &b);
    buf_free(&b);
}

static void serve_video_map(nas *e, http_req *r, slice rest)
{
    const char *slash = memchr(rest.p, '/', rest.n);
    char artcc[NAS_ID_MAX + 1], map[NAS_ID_MAX + 8], rel[256];
    const nas_artcc *a;
    buf b;
    size_t ml;
    if (slash == NULL || safe_id(slice_make(rest.p, (size_t)(slash - rest.p)), artcc, sizeof artcc) != 0 ||
        safe_id(slice_drop(rest, (size_t)(slash - rest.p) + 1u), map, sizeof map) != 0 ||
        (a = artcc_by_id(e, artcc)) == NULL) {
        not_found(r);
        return;
    }
    ml = strlen(map);
    if (ml <= 8 || strcmp(map + ml - 8, ".geojson") != 0) {
        not_found(r);
        return;
    }
    map[ml - 8] = '\0';
    if (!nas_artcc_video_map(a, map)) {
        not_found(r);
        return;
    }
    buf_init(&b, 256u << 20);
    nas_cat(rel, sizeof rel, "VideoMaps/", artcc, "/", map, ".geojson", (const char *)NULL);
    if (nas_sync_want(e, rel, r)) {
        buf_free(&b);
        return;
    }
    if ((e->data_dir ? data_file(e, rel, &b) : nas_demo_video_map(map, &b)) != 0) {
        buf_free(&b);
        not_found(r);
        return;
    }
    http_respond_buf(r, 200, "application/geo+json", NULL, &b);
    buf_free(&b);
}

static void serve_aliases(nas *e, http_req *r, slice rest)
{
    char name[NAS_ID_MAX + 8], rel[128];
    size_t n;
    buf b;
    if (safe_id(rest, name, sizeof name) != 0 || (n = strlen(name)) <= 4 || strcmp(name + n - 4, ".txt") != 0) {
        not_found(r);
        return;
    }
    name[n - 4] = '\0';
    if (artcc_by_id(e, name) == NULL) {
        not_found(r);
        return;
    }
    if (e->data_dir == NULL) {
        const char *t = nas_demo_aliases();
        http_respond(r, 200, "text/plain; charset=utf-8", NULL, t, strlen(t));
        return;
    }
    nas_cat(rel, sizeof rel, "Aliases/", name, ".txt", (const char *)NULL);
    if (nas_sync_want(e, rel, r))
        return;
    buf_init(&b, 64u << 20);
    if (data_file(e, rel, &b) != 0)
        not_found(r);
    else
        http_respond_buf(r, 200, "text/plain; charset=utf-8", NULL, &b);
    buf_free(&b);
}

static void serve_data(nas *e, http_req *r, const char *file)
{
    buf b;
    buf_init(&b, 256u << 20);
    if (strcmp(file, "NavData.dat") == 0) {
        buf_put(&b, e->nav_bytes.p, e->nav_bytes.len); /* what the engine reads */
    } else if (e->data_dir != NULL && !e->ac_builtin && data_file(e, file, &b) == 0) {
        /* from the directory */
    } else {
        /* the engine's built-in types, as it separates them */
        buf_reset(&b);
        if (strcmp(file, "AircraftCwt.json") == 0)
            nas_acdata_builtin_cwt_json(&b);
        else
            nas_acdata_builtin_specs_json(&b);
    }
    http_respond_buf(r, 200, strcmp(file, "NavData.dat") == 0 ? "application/octet-stream" : "application/json", NULL,
                     &b);
    buf_free(&b);
}

/* ---- sign-in ------------------------------------------------------------------------ */

static void auth_answer(http_req *r, const char *token, const char *error)
{
    buf b;
    buf_init(&b, 1024);
    if (token) {
        buf_puts(&b, "{\"success\":true,\"token\":");
        json_put_string(&b, token);
        buf_putc(&b, '}');
    } else {
        buf_puts(&b, "{\"success\":false,\"error_msg\":");
        json_put_string(&b, error);
        buf_putc(&b, '}');
    }
    /* Failures are 200 too: the client shows error_msg only then. */
    respond_json(r, 200, &b);
    buf_free(&b);
}

static void random_hex(nas *e, char *out, size_t nbytes)
{
    unsigned char raw[32];
    if (nbytes > sizeof raw)
        nbytes = sizeof raw;
    if (e->cfg.random)
        e->cfg.random(e->cfg.random_ud, raw, nbytes);
    else
        (void)crypto_random(raw, nbytes);
    hex_encode(raw, nbytes, out);
    out[2 * nbytes] = '\0';
    crypto_wipe_mem(raw, sizeof raw);
}

static void sign_in(nas *e, http_req *r)
{
    json_tok t[16];
    char cid_s[16], secret[NAS_SECRET_MAX];
    int k, ci, pi;
    uint64_t cid = 0;
    nas_cred *slot = NULL;
    size_t i;
    long long now = nas_wall_ms(e);
    k = json_parse(http_body(r), t, 16);
    ci = k > 0 ? json_get(t, 0, "cid") : -1;
    pi = k > 0 ? json_get(t, 0, "password") : -1;
    if (ci < 0 || pi < 0 || json_string(&t[ci], cid_s, sizeof cid_s) != 0 ||
        json_string(&t[pi], secret, sizeof secret) != 0) {
        auth_answer(r, NULL, "Malformed sign-in request.");
        return;
    }
    if (slice_to_u64(slice_cstr(cid_s), 10, &cid) != 0 || cid == 0 || cid > 0xffffffffull) {
        /* With an account from the launcher the client's own does not matter. */
        if (e->cfg.login_cid == 0) {
            crypto_wipe_mem(secret, sizeof secret);
            auth_answer(r, NULL, "The CID must be a number.");
            return;
        }
        cid = 0;
    }
    for (i = 0; i < NAS_MAX_TOKENS; i++)
        if (e->tok[i].token[0] == '\0' || e->tok[i].expires_ms < now) {
            slot = &e->tok[i];
            break;
        }
    if (slot == NULL) {
        slot = &e->tok[0];
        for (i = 1; i < NAS_MAX_TOKENS; i++)
            if (e->tok[i].expires_ms < slot->expires_ms)
                slot = &e->tok[i];
    }
    crypto_wipe_mem(slot, sizeof *slot);
    random_hex(e, slot->token, 20);
    slot->cid = (uint32_t)cid;
    memcpy(slot->secret, secret, sizeof secret);
    slot->expires_ms = now + TOKEN_LIFE_MS;
    crypto_wipe_mem(secret, sizeof secret);
    e->st.sign_ins++;
    auth_answer(r, slot->token, NULL);
}

static nas_cred *bearer(nas *e, http_req *r)
{
    slice a = http_header(r, "Authorization");
    long long now = nas_wall_ms(e);
    size_t i;
    if (!slice_has_prefix(a, "Bearer "))
        return NULL;
    a = slice_drop(a, 7);
    for (i = 0; i < NAS_MAX_TOKENS; i++) {
        nas_cred *c = &e->tok[i];
        size_t n = strlen(c->token);
        if (n > 0 && n == a.n && c->expires_ms >= now && crypto_ct_equal(c->token, a.p, n))
            return c;
    }
    return NULL;
}

/* ---- the hub --------------------------------------------------------------------------- */

static void negotiate(nas *e, http_req *r)
{
    nas_cred *c = bearer(e, r);
    nas_neg *slot = NULL;
    long long now = nas_wall_ms(e);
    size_t i;
    buf b;
    if (c == NULL) {
        http_respond(r, 401, "text/plain", NULL, "Sign in first", 13);
        return;
    }
    for (i = 0; i < NAS_MAX_NEG; i++)
        if (e->neg[i].id[0] == '\0' || e->neg[i].expires_ms < now) {
            slot = &e->neg[i];
            break;
        }
    if (slot == NULL)
        slot = &e->neg[0];
    crypto_wipe_mem(slot, sizeof *slot);
    random_hex(e, slot->id, 11);
    slot->cid = c->cid;
    memcpy(slot->secret, c->secret, sizeof slot->secret);
    slot->expires_ms = now + NEG_LIFE_MS;
    buf_init(&b, 1024);
    buf_puts(&b, "{\"negotiateVersion\":0,\"connectionId\":");
    json_put_string(&b, slot->id);
    buf_puts(&b, ",\"availableTransports\":[{\"transport\":\"WebSockets\",\"transferFormats\":[\"Binary\"]}]}");
    respond_json(r, 200, &b);
    buf_free(&b);
}

static void hub_close(void *ud, nas_hub *h)
{
    (void)ud;
    (void)h; /* freed by nas_service */
}

static void upgrade(nas *e, http_req *r)
{
    char id[32];
    nas_neg *n = NULL;
    nas_conn *c;
    nas_hub_config hc;
    long long now = nas_wall_ms(e);
    size_t i;
    if (bearer(e, r) == NULL) {
        http_respond(r, 401, "text/plain", NULL, "Sign in first", 13);
        return;
    }
    if (http_form_get(http_query(r), "id", id, sizeof id) == 0)
        for (i = 0; i < NAS_MAX_NEG; i++)
            if (e->neg[i].id[0] && e->neg[i].expires_ms >= now && strcmp(e->neg[i].id, id) == 0)
                n = &e->neg[i];
    if (n == NULL) {
        http_respond(r, 404, "text/plain", NULL, "No such connection", 18);
        return;
    }
    if (e->nconn >= NAS_MAX_CONNS) {
        http_respond(r, 503, "text/plain", NULL, "Too many connections", 20);
        return;
    }
    c = calloc(1, sizeof *c);
    if (c == NULL) {
        http_respond(r, 500, "text/plain", NULL, "", 0);
        return;
    }
    c->e = e;
    memcpy(c->conn_id, n->id, sizeof c->conn_id);
    c->cid = n->cid;
    memcpy(c->secret, n->secret, sizeof c->secret);
    crypto_wipe_mem(n, sizeof *n);
    memset(&hc, 0, sizeof hc);
    hc.on_invoke = nas_hub_invoke;
    hc.on_close = hub_close;
    hc.ud = c;
    hc.ping_ms = e->cfg.hub_ping_ms;
    hc.timeout_ms = e->cfg.hub_timeout_ms;
    c->h = nas_hub_accept(r, &hc);
    if (c->h == NULL) {
        crypto_wipe_mem(c, sizeof *c);
        free(c);
        http_respond(r, 400, "text/plain", NULL, "WebSocket upgrade expected", 26);
        return;
    }
    e->conn[e->nconn++] = c;
    e->st.hubs++;
}

/* ---- METARs over v2 --------------------------------------------------------------------- */

static void metar_finish(nas_wait *w)
{
    if (w->r != NULL)
        http_respond_buf(w->r, 200, "text/plain; charset=utf-8", NULL, &w->text);
    nas_wait_free(w);
}

static void metar(nas *e, http_req *r)
{
    char ids[128];
    nas_wait *w;
    const char *s;
    if (http_form_get(http_query(r), "id", ids, sizeof ids) != 0 || e->state != NAS_S_ONLINE ||
        (w = nas_wait_new(e, W_METAR)) == NULL) {
        http_respond(r, 200, "text/plain", NULL, "", 0);
        return;
    }
    w->r = r;
    w->deadline_ms = nas_wall_ms(e) + METAR_WAIT_MS;
    for (s = ids; *s && w->nst < 8u;) {
        size_t k = 0;
        while (*s == ',' || *s == ' ')
            s++;
        while (*s && *s != ',' && k < sizeof w->stations[0] - 1u)
            w->stations[w->nst][k++] = *s++;
        while (*s && *s != ',')
            s++;
        w->stations[w->nst][k] = '\0';
        if (k > 0) {
            v2_msg m;
            v2_msg_init(&m, V2_MSG_METAR_REQUEST);
            m.u.metar_request.station = slice_cstr(w->stations[w->nst]);
            if (nas_send(e, &m) == 0)
                w->nst++;
        }
    }
    if (w->nst == 0)
        metar_finish(w);
}

void nas_metar_answer(nas *e, slice station, const char *text, size_t n)
{
    size_t i;
    unsigned k;
    for (i = 0; i < NAS_MAX_WAIT; i++) {
        nas_wait *w = &e->w[i];
        if (w->kind != W_METAR)
            continue;
        for (k = 0; k < w->nst; k++)
            if (!(w->got >> k & 1u) && slice_eq_cstr(station, w->stations[k])) {
                w->got |= 1u << k;
                if (text != NULL && n > 0) {
                    buf_put(&w->text, text, n);
                    buf_puts(&w->text, "\r\n");
                }
                if (w->got == (1u << w->nst) - 1u)
                    metar_finish(w);
                return;
            }
    }
}

void nas_metar_expire(nas *e, long long now_ms)
{
    size_t i;
    for (i = 0; i < NAS_MAX_WAIT; i++)
        if (e->w[i].kind == W_METAR && now_ms > e->w[i].deadline_ms)
            metar_finish(&e->w[i]);
}

/* ---- routing ------------------------------------------------------------------------------ */

void nas_http_handler(void *ctx, http_req *r)
{
    nas *e = ctx;
    slice p = http_path(r), m = http_method(r);
    int get = slice_eq_cstr(m, "GET") || slice_eq_cstr(m, "HEAD"), post = slice_eq_cstr(m, "POST");
    if (nas_sync_hold(e, r))
        return; /* answered once the facility data is here */
    e->st.http_requests++;
    if (slice_has_prefix(p, "/display/"))
        nas_browser(e, r);
    else if (get && (slice_eq_cstr(p, "/") || slice_eq_cstr(p, "/configuration")))
        configuration(e, r);
    else if (get && slice_eq_cstr(p, "/status.json"))
        status_doc(e, r);
    else if (get && slice_eq_cstr(p, "/LatestVersion.json")) {
        /* No newer client version to offer. */
        static const char v[] = "{\"version\":\"0.0.0\",\"updaterUrl\":\"\"}";
        http_respond(r, 200, "application/json", NULL, v, sizeof v - 1u);
    } else if (post && slice_eq_cstr(p, "/api/fsd-jwt"))
        sign_in(e, r);
    else if (get && slice_eq_cstr(p, "/api/artcc-summaries"))
        summaries(e, r);
    else if (get && slice_has_prefix(p, "/api/artccs/"))
        serve_artcc(e, r, slice_drop(p, 12));
    else if (get && slice_has_prefix(p, "/videomaps/"))
        serve_video_map(e, r, slice_drop(p, 11));
    else if (get && slice_has_prefix(p, "/aliases/"))
        serve_aliases(e, r, slice_drop(p, 9));
    else if (get && slice_has_prefix(p, "/towercab/"))
        serve_cab(e, r, slice_drop(p, 10));
    else if (get && slice_eq_cstr(p, "/NavData.dat"))
        serve_data(e, r, "NavData.dat");
    else if (get && slice_eq_cstr(p, "/AircraftSpecs.json"))
        serve_data(e, r, "AircraftSpecs.json");
    else if (get && slice_eq_cstr(p, "/AircraftCwt.json"))
        serve_data(e, r, "AircraftCwt.json");
    else if (get && slice_eq_cstr(p, "/metar"))
        metar(e, r);
    else if (post && slice_eq_cstr(p, "/hubs/client/negotiate"))
        negotiate(e, r);
    else if (get && slice_eq_cstr(p, "/hubs/client"))
        upgrade(e, r);
    else
        not_found(r);
}

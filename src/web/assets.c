/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Static assets, embedded at build time from src/web/static/ by tools/embed.c.
 *
 * Pages link them as /static/<name>?v=<content hash>. A request carrying the
 * current hash may be cached forever; any other request must revalidate, so
 * a new build reaches every browser on its next page load. */
#include <string.h>

#include "web/internal.h"
#include "web_assets.h" /* generated: APP_CSS, LIVE_JS (+ _LEN, _HASH) */

typedef struct {
    const char *path;
    const char *url; /* path?v=hash */
    const char *type;
    const char *hash;
    const char *body;
    size_t len;
} asset;

static const asset ASSETS[] = {
    {"/static/app.css", "/static/app.css?v=" APP_CSS_HASH, "text/css; charset=utf-8", APP_CSS_HASH, APP_CSS,
     APP_CSS_LEN},
    {"/static/live.js", "/static/live.js?v=" LIVE_JS_HASH, "text/javascript; charset=utf-8", LIVE_JS_HASH, LIVE_JS,
     LIVE_JS_LEN},
};

const char *asset_url(const char *path)
{
    size_t i;
    for (i = 0; i < sizeof ASSETS / sizeof ASSETS[0]; i++)
        if (strcmp(ASSETS[i].path, path) == 0)
            return ASSETS[i].url;
    return path;
}

int assets_route(http_req *r)
{
    slice p = http_path(r);
    char v[32];
    size_t i;
    if (!slice_has_prefix(p, "/static/"))
        return 0;
    for (i = 0; i < sizeof ASSETS / sizeof ASSETS[0]; i++) {
        const asset *a = &ASSETS[i];
        int current;
        if (!slice_eq_cstr(p, a->path))
            continue;
        current = http_form_get(http_query(r), "v", v, sizeof v) == 0 && strcmp(v, a->hash) == 0;
        http_respond(r, 200, a->type,
                     current ? "Cache-Control: public, max-age=31536000, immutable\r\n" NOSNIFF
                             : "Cache-Control: no-cache\r\n" NOSNIFF,
                     a->body, a->len);
        return 1;
    }
    return 0;
}

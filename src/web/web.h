/* Web layer: pages, JSON API v1, data feeds and the live stream.
 * Runs on the loop thread; uses fsd/control.h for live state and worker jobs
 * for anything that touches SQLite or bcrypt.
 */
#ifndef OPENFSD_WEB_WEB_H
#define OPENFSD_WEB_WEB_H

#include "app/auth.h"
#include "app/settings.h"
#include "db/db.h"
#include "fsd/control.h"
#include "http/http.h"
#include "net/loop.h"
#include "net/workers.h"

typedef struct web web;

typedef struct {
    loop *l;
    workers *w;
    fsd_server *fsd;
    db *d;
    settings *s;
    auth *a;
    const char *version;
    /* If set, requests from this peer IP (a reverse proxy) are attributed to
     * the last X-Forwarded-For address for rate limiting and caps. */
    const char *trusted_proxy;
} web_deps;

web *web_new(const web_deps *deps);
/* http_handler for http_config.handler (ctx = the web). */
void web_handle(void *ctx, http_req *r);
/* Call about once a second: pushes live-stream deltas and heartbeats. */
void web_tick(web *w);
void web_free(web *w);

#endif

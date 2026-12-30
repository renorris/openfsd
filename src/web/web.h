/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Web layer: pages, JSON API v1, data feeds and the live stream.
 * Runs on the loop thread; uses fsd/control.h for live state and worker jobs
 * for anything that touches SQLite or bcrypt.
 */
#ifndef OPENFSD_WEB_WEB_H
#define OPENFSD_WEB_WEB_H

#include "app/airports.h"
#include "app/auth.h"
#include "app/settings.h"
#include "store/store.h"
#include "fsd/control.h"
#include "http/http.h"
#include "net/loop.h"
#include "net/workers.h"
#include "ops/backup.h"
#include "ops/health.h"
#include "v2srv/v2srv.h"

typedef struct web web;

typedef struct {
    loop *l;
    workers *w;
    fsd_server *fsd;
    store *d;
    settings *s;
    auth *a;
    const char *version;
    /* If set, requests from this peer IP (a reverse proxy) are attributed to
     * the last X-Forwarded-For address for rate limiting and caps. */
    const char *trusted_proxy;
    /* Operations (all optional): /readyz and /metrics read these. */
    health *health;
    backup_sched *backup;
    /* /metrics needs "Authorization: Bearer <this>" when set; when NULL it is
     * served to loopback clients only. */
    const char *metrics_token;
    /* The limits on password attempts (net/pwguard.h), shared with every other
     * way to log in; NULL: the website makes its own. */
    pwguard *guard;
    /* A clustered node (optional): /readyz adds the group's state (a JSON
     * object), /metrics appends the group's lines. Loop thread, cheap. */
    void (*cluster_json)(void *ctx, buf *out);
    void (*cluster_metrics)(void *ctx, buf *out);
    void *cluster_ctx;
    /* The node's role in a multi-server network (optional, src/ctl):
     * /readyz adds "roles" (a JSON object), /metrics the role's lines. */
    void (*roles_json)(void *ctx, buf *out);
    void (*roles_metrics)(void *ctx, buf *out);
    void *roles_ctx;
    /* Weather reports (optional, app/metar.h): their lines in /metrics. */
    void (*metar_metrics)(void *ctx, buf *out);
    void *metar_ctx;
    /* The same for the winds aloft (optional, app/winds.h). */
    void (*winds_metrics)(void *ctx, buf *out);
    void *winds_ctx;
    /* X-Plane's airports for the sweatbox: the section of the settings, the API and lines in /metrics. NULL: this server has
     * no sweatbox. */
    airports *airports;
    /* The v2 server (optional): join link on the overview, v2 in /readyz
     * and /metrics. Its sessions are listed through fsd/control.h. */
    v2srv *v2;
    /* Plaintext FSD listens on a non-loopback address: staff pages say so. */
    int fsd_plaintext_public;
    /* Flight plans relink within this long (s) of their last activity
     * (--flight-plan-relink); 0: plans are not kept here (an edge: the
     * core's store has them), so prefiling is refused. */
    long long fp_relink_s;
} web_deps;

web *web_new(const web_deps *deps);
/* http_handler for http_config.handler (ctx = the web). */
void web_handle(void *ctx, http_req *r);
/* For http_config.body_max: most requests have no use for a body, or a small one. */
size_t web_body_max(void *ctx, const http_req *r);
/* The HTTP server serving this web, for its request counters in /metrics. */
void web_set_http(web *w, http_server *http);
/* Call about once a second: pushes live-stream deltas and heartbeats. */
void web_tick(web *w);
/* How long the loop may sleep before web_tick has something to do, at most
 * max_ms: the live stream, and the hourly purge. */
int web_wait_ms(const web *w, long long now_ms, int max_ms);
/* How many watch the live stream (/api/v1/live). */
size_t web_watchers(const web *w);
/* The server stops: password checks that wait for their turn are not run any
 * more. After http_stop, before workers_stop. w may be NULL. */
void web_stop(web *w);
void web_free(web *w);

#endif

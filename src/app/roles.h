/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Server roles (docs/deployment.md): the `--role` flags of `openfsd serve`
 * and the glue between main.c, the v2 server and the control plane
 * (src/ctl).
 *
 *   (default)     all-in-one: core and edge in one process. Edges that
 *                 point at it make it their core (growing is additive).
 *   --role core   the core alone: accounts, sectors, plans, the session
 *                 registry, the edge directory. No clients.
 *   --role edge   clients connect here; logins, plans and sectors go to
 *                 the core (--core, repeatable: a core group's nodes).
 *   --role relay  forwards edge-to-edge traffic between regions. Stateless.
 */
#ifndef OPENFSD_APP_ROLES_H
#define OPENFSD_APP_ROLES_H

#include <signal.h>
#include <stddef.h>

#include "cluster/group.h"
#include "core/buf.h"
#include "ctl/ctl.h"
#include "fsd/server.h"
#include "net/loop.h"
#include "net/workers.h"
#include "store/store.h"
#include "v2srv/v2srv.h"

enum { ROLE_ALL = 0, ROLE_CORE, ROLE_EDGE, ROLE_RELAY };

typedef struct {
    int role;                         /* ROLE_* */
    const char *role_text;
    const char *cores[CTL_MAX_CORES]; /* join links of the core(s), in failover order */
    size_t ncores;
    const char *edge_keys;            /* core: comma-separated key texts of edges and relays, "any" for labs */
    const char *region;               /* edges and relays */
    const char *relay_policy;         /* never | auto | always */
    const char *canary;               /* seconds between canary rounds; "off" (default) */
    const char *margin_nm;
    int hidden;                       /* a relay: as in v2srv_config (from --v2-hidden) */
} roles_opts;

/* Defaults and OPENFSD_ROLE, OPENFSD_CORE (comma-separated), OPENFSD_EDGE_KEYS,
 * OPENFSD_REGION, OPENFSD_RELAY_POLICY, OPENFSD_CANARY, OPENFSD_MARGIN_NM. */
void roles_opts_env(roles_opts *o);
/* A role flag: how many argv entries it took (2), or 0 if not one. -1 bad. */
int roles_flag(roles_opts *o, const char *arg, const char *val);
/* Check the combination (logs why not). 0 ok. */
int roles_check(const roles_opts *o);

typedef struct roles roles;

/* Before v2srv_start: the control plane for this node's role(s). Fills
 * vc's hooks (an edge also loses vc->db: its store is the core's). d, w,
 * auth: the core's store, workers and password check (NULL d on an edge).
 * grp: the core group this node belongs to, or NULL. NULL on failure. */
roles *roles_new(const roles_opts *o, v2srv_config *vc, store *d, workers *w, group *grp, fsd_auth_fn auth,
                 void *auth_ctx);
int roles_attach(roles *r, v2srv *v);
/* Before v2srv_stop. */
void roles_stop(roles *r);
void roles_free(roles *r);
/* Shutdown or upgrade: an edge tells its clients to move to other edges. */
void roles_drain(roles *r);
/* Its clients that can still do so (0: none, or there is no other edge). */
size_t roles_to_move(roles *r);
ctl *roles_ctl(roles *r);
/* It is core and edge itself, and has no other core: who is online here is known nowhere else. */
int roles_alone(const roles *r);
/* After each loop turn: canaries (when on). */
void roles_tick(roles *r, long long now_ms);

/* health and web hooks (ctx: the roles) */
int roles_ready_cb(void *ctx, text_lang lang, char *why, size_t cap);
void roles_json_cb(void *ctx, buf *out);
void roles_metrics_cb(void *ctx, buf *out);

/* A relay process: its own endpoint on listen ("host:port"), until *stop.
 * 0 on a clean stop. */
int roles_relay_main(const roles_opts *o, const char *listen, const noise_keypair *key, const char *public_host,
                     unsigned id, volatile sig_atomic_t *stop);

#endif

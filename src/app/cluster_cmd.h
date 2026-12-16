/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The cluster flags shared by the server and `openfsd cluster`, starting a
 * node's group from them, and the `openfsd cluster` admin command.
 * See docs/clustering.md ("Operating a group").
 */
#ifndef OPENFSD_APP_CLUSTER_CMD_H
#define OPENFSD_APP_CLUSTER_CMD_H

#include "cluster/group.h"
#include "core/buf.h"

typedef struct {
    const char *cluster_id;   /* --cluster-id (env OPENFSD_CLUSTER_ID); set = clustered */
    const char *node_id;      /* --node-id */
    const char *peers;        /* --peers id@ip:port#key[/role],... */
    const char *listen;       /* --cluster-listen ip:port */
    const char *dir;          /* --cluster-dir (default "cluster") */
    const char *key_path;     /* --cluster-key (default <dir>/node.key) */
    const char *spare_after;  /* --cluster-spare-after 5m (off = never) */
    const char *heartbeat_ms; /* --cluster-heartbeat-ms */
    const char *election_ms;  /* --cluster-election-ms */
    int bootstrap;            /* --cluster-bootstrap */
} cluster_flags;

/* Defaults from the environment (OPENFSD_CLUSTER_ID, _NODE_ID, _PEERS,
 * _LISTEN, _DIR, _KEY, _SPARE_AFTER). */
void cluster_flags_env(cluster_flags *f);
/* If arg is a cluster flag, take it (and val when it needs one) and return
 * how many arguments it used (1 or 2); 0 if it is not one. */
int cluster_flag(cluster_flags *f, const char *arg, const char *val);
int cluster_enabled(const cluster_flags *f);
const char *cluster_usage(void);

/* Start this node's group. *role gets its CNET_ROLE_*. NULL on error (logged). */
group *cluster_start(const cluster_flags *f, void (*on_config)(void *ctx, const char *key), void *ctx, int *role);

/* `openfsd cluster <command> ...`: exit code; what to print goes to out. */
int cluster_cmd_main(int argc, char **argv, buf *out);

#endif

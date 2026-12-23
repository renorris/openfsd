/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Client side of the cluster's admin commands (cnet.h CNET_ADM_*): one
 * transport connection to one member, with its own event loop, used by
 * `openfsd cluster ...` and the drill driver (tests/cluster/). Blocking;
 * one thread per client.
 */
#ifndef OPENFSD_CLUSTER_ADMIN_H
#define OPENFSD_CLUSTER_ADMIN_H

#include <stddef.h>
#include <stdint.h>

#include "cluster/cnet.h"
#include "core/buf.h"
#include "crypto/noise.h"

typedef struct cadmin cadmin;

/* Connect to `target` (its key pinned) as an admin of cluster_id with key
 * (a member's key or one listed in the node's --cluster-admin-keys). NULL
 * if no connection within timeout_ms. */
cadmin *cadmin_open(const char *cluster_id, const noise_keypair *key, const cnet_peer *target, unsigned timeout_ms);
void cadmin_close(cadmin *a);

/* Send one command (args: its encoded arguments) and wait for the answer.
 * 0 with *status (0 ok, GROUP_* codes, -1) and the payload in out; -1 if the
 * connection failed or nothing came back within timeout_ms. */
int cadmin_call(cadmin *a, int cmd, const void *args, size_t n, long long *status, buf *out, unsigned timeout_ms);

#endif

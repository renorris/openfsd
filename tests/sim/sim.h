/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Deterministic simulation of a Raft group.
 *
 * N nodes run in one process on a simulated network and clock driven by one
 * seed: message drop, delay, duplication and reordering, symmetric,
 * asymmetric and minority partitions, crashes (including mid-write, with torn
 * log tails), restarts from persisted state, disk loss (the node rejoins
 * under a new id as a learner), clock-rate skew, membership changes and
 * leadership transfers. Invariants are checked continuously; a failure
 * reports the seed, and rerunning the seed replays it exactly.
 */
#ifndef OPENFSD_TESTS_RAFTSIM_H
#define OPENFSD_TESTS_RAFTSIM_H

#include <stdint.h>

typedef struct {
    uint64_t seed;
    uint64_t steps;  /* events in the chaos phase */
    int verbose;     /* 1: trace events to stderr */
    int store;       /* 1: run the replicated SQLite state machine (cluster/rsm.h) on
                        temporary files instead of the KV model */
} raftsim_opts;

typedef struct {
    int ok;
    char why[512];
    uint64_t events, sim_ms;
    uint64_t ops_ok, ops_unknown, ops_failed, reads_ok;
    uint64_t elections, max_term, leader_changes;
    uint64_t crashes, torn, wipes, restarts;
    uint64_t conf_changes, transfers, snapshots_sent;
    uint64_t lin_checked, lin_gaveup;
    uint64_t claims_ok, audit_dups;  /* store mode */
    int voters, witness;
} raftsim_result;

int raftsim_run(const raftsim_opts *o, raftsim_result *r);

#endif

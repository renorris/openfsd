/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A small replicated key-value state machine (u64 keys and values) for
 * tests and simulation; a model of what a replicated store plugs into
 * raft_node. Commands (little-endian):
 *   PUT  u8 1, u64 key, u64 value          -> no result
 *   CAS  u8 2, u64 key, u64 expect, u64 new -> u8 swapped, u64 value before
 *   GET  u8 3, u64 key                     -> u64 value (a read through the log)
 * A missing key reads as 0. Snapshots: u64 applied index, u64 count, then
 * count (key, value) pairs. */
#ifndef OPENFSD_CLUSTER_KV_H
#define OPENFSD_CLUSTER_KV_H

#include <stddef.h>
#include <stdint.h>

#include "cluster/raft_node.h"
#include "core/buf.h"

enum { KV_PUT = 1, KV_CAS = 2, KV_GET = 3 };

#define KV_MAX_KEYS 65536u

typedef struct {
    uint64_t *keys, *vals; /* sorted by key */
    size_t n, cap;
    uint64_t applied;      /* index of the last entry applied */
} kv_store;

extern const raft_sm kv_sm;

void kv_init(kv_store *kv);
void kv_free(kv_store *kv);
uint64_t kv_get(const kv_store *kv, uint64_t key);
/* Order-independent digest of the contents. */
uint64_t kv_hash(const kv_store *kv);

void kv_cmd_put(buf *b, uint64_t key, uint64_t val);
void kv_cmd_cas(buf *b, uint64_t key, uint64_t expect, uint64_t val);
void kv_cmd_get(buf *b, uint64_t key);

#endif

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Durable Raft storage: the log, the hard state and the latest snapshot.
 *
 * Two files per node, named from a path prefix:
 *   <prefix>.log   append-only records, each with a length and CRC-32C;
 *                  recovery stops at the first bad record and discards the
 *                  torn tail (only unsynced writes can be torn)
 *   <prefix>.snap  the latest snapshot, written to a temporary file, synced
 *                  and renamed over the old one
 * Compaction rewrites the log the same way. Formats: docs/clustering.md.
 *
 * All file access goes through rfs_ops, so the same code runs on real files
 * (rfs_stdio) and on an in-memory filesystem that can simulate crashes and
 * torn writes (rfs_mem).
 */
#ifndef OPENFSD_CLUSTER_RAFT_STORE_H
#define OPENFSD_CLUSTER_RAFT_STORE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "cluster/raft.h"
#include "core/buf.h"

#define RSTORE_MAX_FILE ((size_t)1 << 30) /* largest log or snapshot file read back */
#define RSTORE_MAX_PATH 512u

typedef struct {
    /* Read a whole file into out (appending). 0 ok, 1 missing, -1 error. */
    int (*read_file)(void *ctx, const char *path, buf *out);
    /* Replace a file's contents durably and atomically. 0 ok, -1 error. */
    int (*write_atomic)(void *ctx, const char *path, const void *p, size_t n);
    /* Append (may be buffered until sync). 0 ok, -1 error. */
    int (*append)(void *ctx, const char *path, const void *p, size_t n);
    /* Make appended data durable. 0 ok, -1 error. */
    int (*sync)(void *ctx, const char *path);
} rfs_ops;

/* Real files through stdio, file_sync and file_replace. */
typedef struct {
    FILE *f;                    /* file open for appending */
    char path[RSTORE_MAX_PATH]; /* its path */
} rfs_stdio_ctx;
extern const rfs_ops rfs_stdio;
void rfs_stdio_init(rfs_stdio_ctx *c);
void rfs_stdio_close(rfs_stdio_ctx *c);

/* In-memory files for tests and simulation. */
typedef struct memfs memfs;
extern const rfs_ops rfs_mem;
memfs *memfs_new(void);
void memfs_free(memfs *m);
/* Lose what was not synced. With torn != 0 a random prefix of each file's
 * unsynced bytes survives, possibly with a corrupted byte, as on a real
 * disk that lost power mid-write. `rnd` is a caller-chosen random value. */
void memfs_crash(memfs *m, uint64_t rnd, int torn);
/* Bytes held (for tests). */
size_t memfs_size(const memfs *m, const char *path);

typedef struct {
    const rfs_ops *fs;
    void *fsc;
    char log_path[RSTORE_MAX_PATH];
    char snap_path[RSTORE_MAX_PATH];
    raft_hard_state hs;
    uint64_t snap_index;
    uint64_t last_index;
    buf rec;
    int pending; /* unsynced appends */
    int failed;  /* an I/O error happened: the node must stop */
} rstore;

/* What a store held at open. Entries' data point into log_bytes. */
typedef struct {
    raft_hard_state hs;
    raft_snap_meta snap;
    buf snap_data;
    raft_entry *entries;
    size_t n_entries;
    buf log_bytes;
    int repaired; /* a torn tail was discarded */
} rstore_state;

/* Open (creating if needed) and recover. 0 ok, or RAFT_ECORRUPT /
 * RAFT_ENOMEM / RAFT_EINVAL. */
int rstore_open(rstore *s, const rfs_ops *fs, void *fsc, const char *prefix, rstore_state *out);
void rstore_state_free(rstore_state *st);
void rstore_close(rstore *s);

/* Append entries (a first index <= last stored index truncates first). */
int rstore_append(rstore *s, const raft_entry *e, size_t n);
int rstore_set_hs(rstore *s, const raft_hard_state *hs);
int rstore_sync(rstore *s);
/* Save a snapshot and compact the log to it: entries after meta->index are
 * kept only if the stored entry at meta->index has meta->term. Durable on
 * return. */
int rstore_save_snapshot(rstore *s, const raft_snap_meta *meta, const void *data, size_t n);

/* CRC-32C (Castagnoli). */
uint32_t rstore_crc32c(uint32_t crc, const void *p, size_t n);

#endif

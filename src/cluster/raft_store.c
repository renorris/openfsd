/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Durable Raft storage. See raft_store.h and docs/clustering.md. */
#include "cluster/raft_store.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/text.h"
#include "core/thread.h"
#include "text/server.h"

/* ------------------------------------------------------------------ */
/* CRC-32C, 4 bits at a time (small table, portable).                  */

static const uint32_t crc_tab[16] = {
    0x00000000u, 0x105ec76fu, 0x20bd8edeu, 0x30e349b1u, 0x417b1dbcu, 0x5125dad3u,
    0x61c69362u, 0x7198540du, 0x82f63b78u, 0x92a8fc17u, 0xa24bb5a6u, 0xb21572c9u,
    0xc38d26c4u, 0xd3d3e1abu, 0xe330a81au, 0xf36e6f75u,
};

uint32_t rstore_crc32c(uint32_t crc, const void *p, size_t n)
{
    const unsigned char *b = p;
    crc = ~crc;
    while (n--) {
        crc ^= *b++;
        crc = (crc >> 4) ^ crc_tab[crc & 15u];
        crc = (crc >> 4) ^ crc_tab[crc & 15u];
    }
    return ~crc;
}

/* ------------------------------------------------------------------ */
/* Little-endian helpers                                               */

static void put_u32(buf *b, uint32_t v)
{
    unsigned char t[4];
    int i;
    for (i = 0; i < 4; i++)
        t[i] = (unsigned char)((v >> (8 * i)) & 0xffu);
    buf_put(b, t, 4);
}

static void put_u64(buf *b, uint64_t v)
{
    unsigned char t[8];
    int i;
    for (i = 0; i < 8; i++)
        t[i] = (unsigned char)((v >> (8 * i)) & 0xffu);
    buf_put(b, t, 8);
}

static uint32_t get_u32(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t get_u64(const unsigned char *p)
{
    return (uint64_t)get_u32(p) | (uint64_t)get_u32(p + 4) << 32;
}

static void set_u32(unsigned char *p, uint32_t v)
{
    int i;
    for (i = 0; i < 4; i++)
        p[i] = (unsigned char)((v >> (8 * i)) & 0xffu);
}

/* ------------------------------------------------------------------ */
/* stdio filesystem                                                    */

void rfs_stdio_init(rfs_stdio_ctx *c)
{
    c->f = NULL;
    c->path[0] = '\0';
}

void rfs_stdio_close(rfs_stdio_ctx *c)
{
    if (c->f)
        fclose(c->f);
    rfs_stdio_init(c);
}

static int stdio_read(void *ctx, const char *path, buf *out)
{
    rfs_stdio_ctx *c = ctx;
    FILE *f;
    char tmp[65536];
    size_t n;
    if (c->f && strcmp(c->path, path) == 0 && fflush(c->f) != 0)
        return -1;
    f = fopen(path, "rb");
    if (f == NULL)
        return 1;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0)
        buf_put(out, tmp, n);
    n = (size_t)ferror(f);
    fclose(f);
    return (n || out->err) ? -1 : 0;
}

static int path_with(char *dst, size_t cap, const char *a, const char *suffix)
{
    size_t la = strlen(a), ls = strlen(suffix);
    if (la + ls + 1 > cap)
        return -1;
    memcpy(dst, a, la);
    memcpy(dst + la, suffix, ls + 1);
    return 0;
}

static int stdio_write_atomic(void *ctx, const char *path, const void *p, size_t n)
{
    rfs_stdio_ctx *c = ctx;
    char tmp[RSTORE_MAX_PATH + 8];
    FILE *f;
    int ok;
    if (c->f && strcmp(c->path, path) == 0)
        rfs_stdio_close(c); /* Windows cannot replace an open file */
    if (path_with(tmp, sizeof tmp, path, ".new") != 0)
        return -1;
    f = fopen(tmp, "wb");
    if (f == NULL)
        return -1;
    ok = (n == 0 || fwrite(p, 1, n, f) == n) && file_sync(f) == 0;
    if (fclose(f) != 0)
        ok = 0;
    if (!ok || file_replace(tmp, path) != 0) {
        remove(tmp);
        return -1;
    }
    return 0;
}

static int stdio_append(void *ctx, const char *path, const void *p, size_t n)
{
    rfs_stdio_ctx *c = ctx;
    if (c->f == NULL || strcmp(c->path, path) != 0) {
        size_t l = strlen(path);
        rfs_stdio_close(c);
        if (l + 1 > sizeof c->path)
            return -1;
        c->f = fopen(path, "ab");
        if (c->f == NULL)
            return -1;
        memcpy(c->path, path, l + 1);
    }
    return fwrite(p, 1, n, c->f) == n ? 0 : -1;
}

static int stdio_sync(void *ctx, const char *path)
{
    rfs_stdio_ctx *c = ctx;
    if (c->f == NULL || strcmp(c->path, path) != 0)
        return 0;
    return file_sync(c->f);
}

const rfs_ops rfs_stdio = {stdio_read, stdio_write_atomic, stdio_append, stdio_sync};

/* ------------------------------------------------------------------ */
/* In-memory filesystem                                                */

typedef struct {
    char path[RSTORE_MAX_PATH];
    buf data;
    size_t synced;
} memfile;

struct memfs {
    memfile *f;
    size_t n, cap;
};

memfs *memfs_new(void)
{
    return calloc(1, sizeof(memfs));
}

void memfs_free(memfs *m)
{
    size_t i;
    if (m == NULL)
        return;
    for (i = 0; i < m->n; i++)
        buf_free(&m->f[i].data);
    free(m->f);
    free(m);
}

static memfile *mem_find(memfs *m, const char *path, int create)
{
    size_t i, l = strlen(path);
    for (i = 0; i < m->n; i++)
        if (strcmp(m->f[i].path, path) == 0)
            return &m->f[i];
    if (!create || l + 1 > RSTORE_MAX_PATH)
        return NULL;
    if (m->n == m->cap) {
        size_t nc = m->cap ? m->cap * 2 : 4;
        memfile *nf = realloc(m->f, nc * sizeof *nf);
        if (nf == NULL)
            return NULL;
        m->f = nf;
        m->cap = nc;
    }
    memset(&m->f[m->n], 0, sizeof m->f[m->n]);
    memcpy(m->f[m->n].path, path, l + 1);
    buf_init(&m->f[m->n].data, RSTORE_MAX_FILE);
    return &m->f[m->n++];
}

static int mem_read(void *ctx, const char *path, buf *out)
{
    memfile *f = mem_find(ctx, path, 0);
    if (f == NULL)
        return 1;
    buf_put(out, f->data.p, f->data.len);
    return out->err ? -1 : 0;
}

static int mem_write_atomic(void *ctx, const char *path, const void *p, size_t n)
{
    memfile *f = mem_find(ctx, path, 1);
    if (f == NULL)
        return -1;
    buf_reset(&f->data);
    buf_put(&f->data, p, n);
    if (f->data.err)
        return -1;
    f->synced = f->data.len;
    return 0;
}

static int mem_append(void *ctx, const char *path, const void *p, size_t n)
{
    memfile *f = mem_find(ctx, path, 1);
    if (f == NULL)
        return -1;
    buf_put(&f->data, p, n);
    return f->data.err ? -1 : 0;
}

static int mem_sync(void *ctx, const char *path)
{
    memfile *f = mem_find(ctx, path, 0);
    if (f)
        f->synced = f->data.len;
    return 0;
}

const rfs_ops rfs_mem = {mem_read, mem_write_atomic, mem_append, mem_sync};

void memfs_crash(memfs *m, uint64_t rnd, int torn)
{
    size_t i;
    for (i = 0; i < m->n; i++) {
        memfile *f = &m->f[i];
        size_t keep = f->synced;
        size_t extra = f->data.len - f->synced;
        rnd = rnd * 6364136223846793005ull + 1442695040888963407ull;
        if (torn && extra) {
            keep += (size_t)((rnd >> 17) % (extra + 1));
            if (keep > f->synced && ((rnd >> 7) & 1u)) {
                size_t at = f->synced + (size_t)((rnd >> 33) % (keep - f->synced));
                f->data.p[at] = (char)(f->data.p[at] ^ 0x5a);
            }
        }
        f->data.len = keep;
        f->synced = keep;
    }
}

size_t memfs_size(const memfs *m, const char *path)
{
    memfile *f = mem_find((memfs *)(uintptr_t)m, path, 0);
    return f ? f->data.len : 0;
}

/* ------------------------------------------------------------------ */
/* Records                                                             */

#define LOG_MAGIC "ORAFTLOG"
#define SNAP_MAGIC "ORAFTSNP"
#define FILE_VERSION 1u
#define HDR_LEN 12u /* magic + u32 version */
#define REC_HDR 9u  /* u32 len, u32 crc, u8 type */
#define REC_MAX ((size_t)RAFT_MAX_ENTRY + 64)

enum { REC_HS = 1, REC_ENTRY = 2, REC_SNAP = 3 };

static void file_header(buf *b, const char *magic)
{
    buf_put(b, magic, 8);
    put_u32(b, FILE_VERSION);
}

/* Records are: u32 payload length, u32 crc32c(length bytes, type, payload),
 * u8 type, payload. */
static size_t rec_begin(buf *b, int type)
{
    size_t at = b->len;
    unsigned char t = (unsigned char)type;
    put_u32(b, 0);
    put_u32(b, 0);
    buf_put(b, &t, 1);
    return at;
}

static void rec_end(buf *b, size_t at)
{
    uint32_t len, crc;
    if (b->err)
        return;
    len = (uint32_t)(b->len - at - REC_HDR);
    set_u32((unsigned char *)b->p + at, len);
    crc = rstore_crc32c(0, b->p + at, 4);
    crc = rstore_crc32c(crc, b->p + at + 8, 1 + (size_t)len);
    set_u32((unsigned char *)b->p + at + 4, crc);
}

static void rec_hs(buf *b, const raft_hard_state *hs)
{
    size_t at = rec_begin(b, REC_HS);
    put_u64(b, hs->term);
    put_u64(b, hs->vote);
    put_u64(b, hs->commit);
    rec_end(b, at);
}

static void rec_entry(buf *b, const raft_entry *e)
{
    size_t at = rec_begin(b, REC_ENTRY);
    unsigned char t = e->type;
    put_u64(b, e->index);
    put_u64(b, e->term);
    buf_put(b, &t, 1);
    if (e->len)
        buf_put(b, e->data, e->len);
    rec_end(b, at);
}

static void rec_snap(buf *b, const raft_snap_meta *m)
{
    size_t at = rec_begin(b, REC_SNAP);
    put_u64(b, m->index);
    put_u64(b, m->term);
    raft_conf_encode(&m->conf, b);
    rec_end(b, at);
}

/* Parsed log contents. */
typedef struct {
    raft_hard_state hs;
    int has_snap;
    raft_snap_meta snap;
    raft_entry *e;
    size_t n, cap;
    size_t valid_end;
} parsed_log;

static int parsed_push(parsed_log *pl, const raft_entry *e)
{
    if (pl->n == pl->cap) {
        size_t nc = pl->cap ? pl->cap * 2 : 64;
        raft_entry *ne = realloc(pl->e, nc * sizeof *ne);
        if (ne == NULL)
            return -1;
        pl->e = ne;
        pl->cap = nc;
    }
    pl->e[pl->n++] = *e;
    return 0;
}

/* Parse the log; stops at the first damaged record (valid_end marks it).
 * Returns 0, or RAFT_ECORRUPT for damage that a torn write cannot explain,
 * RAFT_ENOMEM. */
static int parse_log(const unsigned char *p, size_t n, parsed_log *pl)
{
    size_t off = HDR_LEN;
    memset(pl, 0, sizeof *pl);
    if (n < HDR_LEN || memcmp(p, LOG_MAGIC, 8) != 0 || get_u32(p + 8) != FILE_VERSION)
        return RAFT_ECORRUPT;
    pl->valid_end = off;
    while (n - off >= REC_HDR) {
        uint32_t len = get_u32(p + off), crc;
        const unsigned char *q;
        int type;
        if (len > REC_MAX || len > n - off - REC_HDR)
            break;
        crc = rstore_crc32c(0, p + off, 4);
        crc = rstore_crc32c(crc, p + off + 8, 1 + (size_t)len);
        if (crc != get_u32(p + off + 4))
            break;
        type = p[off + 8];
        q = p + off + REC_HDR;
        if (type == REC_HS && len == 24) {
            pl->hs.term = get_u64(q);
            pl->hs.vote = get_u64(q + 8);
            pl->hs.commit = get_u64(q + 16);
        } else if (type == REC_ENTRY && len >= 17) {
            raft_entry e;
            uint64_t first = (pl->has_snap ? pl->snap.index : 0) + 1;
            e.index = get_u64(q);
            e.term = get_u64(q + 8);
            e.type = q[16];
            e.len = len - 17;
            e.data = e.len ? q + 17 : NULL;
            if (e.index < first || e.term == 0)
                return RAFT_ECORRUPT;
            /* A record at or below the last index truncates the tail. */
            while (pl->n && pl->e[pl->n - 1].index >= e.index)
                pl->n--;
            if (e.index != first + pl->n)
                return RAFT_ECORRUPT; /* gap */
            if (parsed_push(pl, &e) != 0)
                return RAFT_ENOMEM;
        } else if (type == REC_SNAP && len >= 17) {
            pl->has_snap = 1;
            pl->snap.index = get_u64(q);
            pl->snap.term = get_u64(q + 8);
            if (raft_conf_decode(q + 16, len - 16, &pl->snap.conf) != RAFT_OK)
                return RAFT_ECORRUPT;
            pl->n = 0;
        } else {
            return RAFT_ECORRUPT; /* a whole, checksummed record we do not know */
        }
        off += REC_HDR + len;
        pl->valid_end = off;
    }
    return 0;
}

/* Snapshot file: magic, version, u64 index, u64 term, u32 conf length,
 * conf, u64 data length, data, u32 crc32c of everything before it. */
static int encode_snap(buf *b, const raft_snap_meta *m, const void *data, size_t n)
{
    buf conf;
    uint32_t crc;
    buf_init(&conf, 4096);
    raft_conf_encode(&m->conf, &conf);
    file_header(b, SNAP_MAGIC);
    put_u64(b, m->index);
    put_u64(b, m->term);
    put_u32(b, (uint32_t)conf.len);
    buf_put(b, conf.p, conf.len);
    put_u64(b, (uint64_t)n);
    buf_put(b, data, n);
    buf_free(&conf);
    if (b->err)
        return -1;
    crc = rstore_crc32c(0, b->p, b->len);
    put_u32(b, crc);
    return b->err ? -1 : 0;
}

static int decode_snap(const unsigned char *p, size_t n, raft_snap_meta *m, buf *data)
{
    uint32_t clen;
    uint64_t dlen;
    size_t off;
    if (n < HDR_LEN + 20 + 4 || memcmp(p, SNAP_MAGIC, 8) != 0 || get_u32(p + 8) != FILE_VERSION)
        return -1;
    if (rstore_crc32c(0, p, n - 4) != get_u32(p + n - 4))
        return -1;
    m->index = get_u64(p + 12);
    m->term = get_u64(p + 20);
    clen = get_u32(p + 28);
    off = 32;
    if (clen > n - off - 4 || raft_conf_decode(p + off, clen, &m->conf) != RAFT_OK)
        return -1;
    off += clen;
    if (n - off - 4 < 8)
        return -1;
    dlen = get_u64(p + off);
    off += 8;
    if (dlen != n - off - 4)
        return -1;
    buf_put(data, p + off, (size_t)dlen);
    return data->err ? -1 : 0;
}

/* ------------------------------------------------------------------ */
/* Store                                                               */

void rstore_state_free(rstore_state *st)
{
    buf_free(&st->snap_data);
    buf_free(&st->log_bytes);
    free(st->entries);
    st->entries = NULL;
    st->n_entries = 0;
}

void rstore_close(rstore *s)
{
    buf_free(&s->rec);
}

/* Write a fresh log file: header, snapshot marker, hard state, entries. */
static int rewrite_log(rstore *s, const raft_snap_meta *snap, const raft_entry *e, size_t n)
{
    buf b;
    size_t i;
    int rc;
    buf_init(&b, RSTORE_MAX_FILE);
    file_header(&b, LOG_MAGIC);
    if (snap && snap->index)
        rec_snap(&b, snap);
    rec_hs(&b, &s->hs);
    for (i = 0; i < n; i++)
        rec_entry(&b, &e[i]);
    if (b.err) {
        buf_free(&b);
        return RAFT_ENOMEM;
    }
    rc = s->fs->write_atomic(s->fsc, s->log_path, b.p, b.len);
    buf_free(&b);
    return rc == 0 ? RAFT_OK : RAFT_EIO;
}

int rstore_open(rstore *s, const rfs_ops *fs, void *fsc, const char *prefix, rstore_state *out)
{
    buf raw;
    parsed_log pl;
    raft_snap_meta fsnap;
    int rc, has_fsnap = 0;
    size_t i, keep_from = 0, keep_n;

    memset(s, 0, sizeof *s);
    memset(out, 0, sizeof *out);
    memset(&fsnap, 0, sizeof fsnap);
    memset(&pl, 0, sizeof pl);
    s->fs = fs;
    s->fsc = fsc;
    buf_init(&s->rec, REC_MAX * 2);
    buf_init(&out->snap_data, RSTORE_MAX_FILE);
    buf_init(&out->log_bytes, RSTORE_MAX_FILE);
    if (path_with(s->log_path, sizeof s->log_path, prefix, ".log") != 0 ||
        path_with(s->snap_path, sizeof s->snap_path, prefix, ".snap") != 0)
        return RAFT_EINVAL;

    /* Snapshot file. */
    buf_init(&raw, RSTORE_MAX_FILE);
    rc = fs->read_file(fsc, s->snap_path, &raw);
    if (rc < 0) {
        buf_free(&raw);
        return RAFT_EIO;
    }
    if (rc == 0) {
        if (decode_snap((const unsigned char *)raw.p, raw.len, &fsnap, &out->snap_data) != 0) {
            buf_free(&raw);
            log_error(TE(server_cluster_log_store_snapshot_damaged), s->snap_path);
            return RAFT_ECORRUPT;
        }
        has_fsnap = 1;
    }
    buf_free(&raw);

    /* Log file. */
    rc = fs->read_file(fsc, s->log_path, &out->log_bytes);
    if (rc < 0)
        return RAFT_EIO;
    if (rc == 1) {
        if (has_fsnap) {
            log_error(TE(server_cluster_log_store_log_missing), s->log_path);
            return RAFT_ECORRUPT;
        }
        rc = rewrite_log(s, NULL, NULL, 0);
        if (rc != RAFT_OK)
            return rc;
        return RAFT_OK;
    }
    rc = parse_log((const unsigned char *)out->log_bytes.p, out->log_bytes.len, &pl);
    if (rc != 0) {
        free(pl.e);
        log_error(TE(server_cluster_log_store_log_damaged), s->log_path);
        return rc;
    }
    if (pl.valid_end < out->log_bytes.len) {
        out->repaired = 1;
        log_warn(TE(server_cluster_log_store_torn_tail), (unsigned long long)(out->log_bytes.len - pl.valid_end),
                 s->log_path);
    }
    /* Reconcile with the snapshot file, which may be newer than the log's
     * compaction marker if we crashed between the two writes. */
    if (pl.has_snap && (!has_fsnap || fsnap.index < pl.snap.index)) {
        free(pl.e);
        log_error(TE(server_cluster_log_store_compacted_past), s->snap_path);
        return RAFT_ECORRUPT;
    }
    if (has_fsnap) {
        out->snap = fsnap;
        if (!pl.has_snap || pl.snap.index < fsnap.index) {
            /* Keep entries after the snapshot only if the log agrees at it. */
            uint64_t first = (pl.has_snap ? pl.snap.index : 0) + 1;
            int agree = 0;
            if (fsnap.index >= first && fsnap.index < first + pl.n &&
                pl.e[fsnap.index - first].term == fsnap.term)
                agree = 1;
            keep_from = agree ? (size_t)(fsnap.index - first + 1) : pl.n;
        }
    }
    keep_n = pl.n - keep_from;
    out->hs = pl.hs;
    if (keep_n) {
        out->entries = malloc(keep_n * sizeof(raft_entry));
        if (out->entries == NULL) {
            free(pl.e);
            return RAFT_ENOMEM;
        }
        for (i = 0; i < keep_n; i++)
            out->entries[i] = pl.e[keep_from + i];
        out->n_entries = keep_n;
    }
    free(pl.e);
    s->hs = out->hs;
    s->snap_index = out->snap.index;
    s->last_index = out->snap.index + out->n_entries;
    if (out->repaired || keep_from) {
        /* Rewrite so the damaged tail (or the stale prefix) is gone before
         * anything is appended after it. The entries' data live in
         * log_bytes, which the rewrite does not touch. */
        rc = rewrite_log(s, &out->snap, out->entries, out->n_entries);
        if (rc != RAFT_OK)
            return rc;
    }
    return RAFT_OK;
}

static int flush_rec(rstore *s)
{
    int rc;
    if (s->failed)
        return RAFT_EIO;
    if (s->rec.err) {
        buf_reset(&s->rec);
        return RAFT_ENOMEM;
    }
    rc = s->fs->append(s->fsc, s->log_path, s->rec.p, s->rec.len);
    buf_reset(&s->rec);
    if (rc != 0) {
        s->failed = 1;
        return RAFT_EIO;
    }
    s->pending = 1;
    return RAFT_OK;
}

int rstore_append(rstore *s, const raft_entry *e, size_t n)
{
    size_t i;
    int rc;
    if (n == 0)
        return RAFT_OK;
    if (e[0].index <= s->snap_index || e[0].index > s->last_index + 1)
        return RAFT_EINVAL;
    for (i = 0; i < n; i++) {
        rec_entry(&s->rec, &e[i]);
        if (s->rec.len >= (1u << 20) || i + 1 == n) {
            rc = flush_rec(s);
            if (rc != RAFT_OK)
                return rc;
        }
    }
    s->last_index = e[n - 1].index;
    return RAFT_OK;
}

int rstore_set_hs(rstore *s, const raft_hard_state *hs)
{
    s->hs = *hs;
    rec_hs(&s->rec, hs);
    return flush_rec(s);
}

int rstore_sync(rstore *s)
{
    if (s->failed)
        return RAFT_EIO;
    if (!s->pending)
        return RAFT_OK;
    if (s->fs->sync(s->fsc, s->log_path) != 0) {
        s->failed = 1;
        return RAFT_EIO;
    }
    s->pending = 0;
    return RAFT_OK;
}

int rstore_save_snapshot(rstore *s, const raft_snap_meta *meta, const void *data, size_t n)
{
    buf b, raw;
    parsed_log pl;
    int rc;
    size_t keep_from;
    uint64_t first;

    if (s->failed)
        return RAFT_EIO;
    if ((rc = rstore_sync(s)) != RAFT_OK)
        return rc;
    buf_init(&b, RSTORE_MAX_FILE);
    if (encode_snap(&b, meta, data, n) != 0) {
        buf_free(&b);
        return RAFT_ENOMEM;
    }
    rc = s->fs->write_atomic(s->fsc, s->snap_path, b.p, b.len);
    buf_free(&b);
    if (rc != 0) {
        s->failed = 1;
        return RAFT_EIO;
    }

    buf_init(&raw, RSTORE_MAX_FILE);
    if (s->fs->read_file(s->fsc, s->log_path, &raw) != 0) {
        buf_free(&raw);
        s->failed = 1;
        return RAFT_EIO;
    }
    rc = parse_log((const unsigned char *)raw.p, raw.len, &pl);
    if (rc != 0) {
        free(pl.e);
        buf_free(&raw);
        s->failed = 1;
        return rc;
    }
    first = (pl.has_snap ? pl.snap.index : 0) + 1;
    if (meta->index >= first && meta->index < first + pl.n && pl.e[meta->index - first].term == meta->term)
        keep_from = (size_t)(meta->index - first + 1);
    else
        keep_from = pl.n;
    rc = rewrite_log(s, meta, pl.e ? pl.e + keep_from : NULL, pl.n - keep_from);
    free(pl.e);
    buf_free(&raw);
    if (rc != RAFT_OK) {
        s->failed = 1;
        return rc;
    }
    s->snap_index = meta->index;
    s->last_index = meta->index + (pl.n - keep_from);
    return RAFT_OK;
}

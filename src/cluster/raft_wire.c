/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Raft message and configuration encoding: fixed-width little-endian fields,
 * a version byte, strict bounds, no trailing bytes. Layout in
 * docs/clustering.md. */
#include "cluster/raft.h"
#include "core/text.h"
#include "text/server.h"

#include <string.h>

/* ---- writer ---- */

static void put_u8(buf *b, unsigned v)
{
    unsigned char c = (unsigned char)(v & 0xffu);
    buf_put(b, &c, 1);
}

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

/* ---- reader ---- */

typedef struct {
    const unsigned char *p;
    size_t n, off;
    int err;
} rd_t;

static int need(rd_t *r, size_t k)
{
    if (r->err || k > r->n - r->off) {
        r->err = 1;
        return 0;
    }
    return 1;
}

static unsigned get_u8(rd_t *r)
{
    if (!need(r, 1))
        return 0;
    return r->p[r->off++];
}

static uint32_t get_u32(rd_t *r)
{
    uint32_t v = 0;
    int i;
    if (!need(r, 4))
        return 0;
    for (i = 0; i < 4; i++)
        v |= (uint32_t)r->p[r->off + (size_t)i] << (8 * i);
    r->off += 4;
    return v;
}

static uint64_t get_u64(rd_t *r)
{
    uint64_t v = 0;
    int i;
    if (!need(r, 8))
        return 0;
    for (i = 0; i < 8; i++)
        v |= (uint64_t)r->p[r->off + (size_t)i] << (8 * i);
    r->off += 8;
    return v;
}

static const unsigned char *get_bytes(rd_t *r, size_t k)
{
    const unsigned char *q;
    if (!need(r, k))
        return NULL;
    q = r->p + r->off;
    r->off += k;
    return q;
}

/* ---- configuration ---- */

int raft_conf_find(const raft_conf *c, raft_id id)
{
    uint32_t i;
    for (i = 0; i < c->n && i < RAFT_MAX_MEMBERS; i++)
        if (c->m[i].id == id)
            return (int)i;
    return -1;
}

int raft_conf_valid(const raft_conf *c)
{
    uint32_t i, j;
    if (c->n > RAFT_MAX_MEMBERS)
        return 0;
    for (i = 0; i < c->n; i++) {
        if (c->m[i].id == 0 || c->m[i].kind > RAFT_WITNESS)
            return 0;
        for (j = 0; j < i; j++)
            if (c->m[j].id == c->m[i].id)
                return 0;
    }
    return 1;
}

static void conf_put(buf *b, const raft_conf *c)
{
    uint32_t i;
    put_u8(b, c->n);
    for (i = 0; i < c->n; i++) {
        put_u64(b, c->m[i].id);
        put_u8(b, c->m[i].kind);
    }
}

static void conf_get(rd_t *r, raft_conf *c)
{
    uint32_t i;
    memset(c, 0, sizeof *c);
    c->n = get_u8(r);
    if (c->n > RAFT_MAX_MEMBERS) {
        r->err = 1;
        c->n = 0;
        return;
    }
    for (i = 0; i < c->n; i++) {
        c->m[i].id = get_u64(r);
        c->m[i].kind = (uint8_t)get_u8(r);
    }
    if (!r->err && !raft_conf_valid(c))
        r->err = 1;
}

int raft_conf_encode(const raft_conf *c, buf *out)
{
    if (!raft_conf_valid(c))
        return RAFT_EINVAL;
    put_u8(out, RAFT_WIRE_VERSION);
    conf_put(out, c);
    return out->err ? RAFT_ENOMEM : RAFT_OK;
}

int raft_conf_decode(const unsigned char *p, size_t n, raft_conf *c)
{
    rd_t r;
    r.p = p;
    r.n = n;
    r.off = 0;
    r.err = 0;
    if (get_u8(&r) != RAFT_WIRE_VERSION)
        return RAFT_EINVAL;
    conf_get(&r, c);
    if (r.err || r.off != n)
        return RAFT_EINVAL;
    return RAFT_OK;
}

/* ---- messages ----
 *
 * header: u8 version, u8 type, u8 flags, u8 zero,
 *         u64 from, to, term, index, log_term, commit, hint_index,
 *             hint_term, ctx, ts, floor
 * APPEND: u32 count, then per entry u64 term, u8 type, u32 len, data
 *         (entry i has index = index + 1 + i)
 * SNAPSHOT: u64 snap.index, snap.term, conf, u64 offset, total,
 *           u32 chunk_len, chunk
 * SNAPSHOT_RESP: u64 snap.index, snap.term, offset
 */

int raft_msg_encode(const raft_msg *m, buf *out)
{
    uint32_t i;
    if (m->type < RAFT_MSG_APPEND || m->type > RAFT_MSG_TYPE_MAX || (m->flags & ~RAFT_F_ALL))
        return RAFT_EINVAL;
    put_u8(out, RAFT_WIRE_VERSION);
    put_u8(out, m->type);
    put_u8(out, m->flags);
    put_u8(out, 0);
    put_u64(out, m->from);
    put_u64(out, m->to);
    put_u64(out, m->term);
    put_u64(out, m->index);
    put_u64(out, m->log_term);
    put_u64(out, m->commit);
    put_u64(out, m->hint_index);
    put_u64(out, m->hint_term);
    put_u64(out, m->ctx);
    put_u64(out, m->ts);
    put_u64(out, m->floor);
    if (m->type == RAFT_MSG_APPEND) {
        if (m->n_entries > RAFT_MAX_MSG_ENTRIES)
            return RAFT_ETOOBIG;
        put_u32(out, m->n_entries);
        for (i = 0; i < m->n_entries; i++) {
            const raft_entry *e = &m->entries[i];
            if (e->len > RAFT_MAX_ENTRY || e->index != m->index + 1 + i)
                return RAFT_EINVAL;
            put_u64(out, e->term);
            put_u8(out, e->type);
            put_u32(out, e->len);
            if (e->len)
                buf_put(out, e->data, e->len);
        }
    } else if (m->type == RAFT_MSG_SNAPSHOT) {
        if (m->chunk_len > RAFT_MAX_CHUNK || !raft_conf_valid(&m->snap.conf))
            return RAFT_EINVAL;
        put_u64(out, m->snap.index);
        put_u64(out, m->snap.term);
        conf_put(out, &m->snap.conf);
        put_u64(out, m->offset);
        put_u64(out, m->total);
        put_u32(out, m->chunk_len);
        if (m->chunk_len)
            buf_put(out, m->chunk, m->chunk_len);
    } else if (m->type == RAFT_MSG_SNAPSHOT_RESP) {
        put_u64(out, m->snap.index);
        put_u64(out, m->snap.term);
        put_u64(out, m->offset);
    }
    if (out->err)
        return RAFT_ENOMEM;
    return RAFT_OK;
}

int raft_msg_decode(const unsigned char *p, size_t n, raft_msg *m, raft_entry *ents,
                    size_t ents_cap)
{
    rd_t r;
    uint32_t i;
    memset(m, 0, sizeof *m);
    if (n > RAFT_MAX_MSG)
        return RAFT_ETOOBIG;
    r.p = p;
    r.n = n;
    r.off = 0;
    r.err = 0;
    if (get_u8(&r) != RAFT_WIRE_VERSION)
        return RAFT_EINVAL;
    m->type = (uint8_t)get_u8(&r);
    m->flags = (uint8_t)get_u8(&r);
    if (get_u8(&r) != 0 || r.err)
        return RAFT_EINVAL;
    if (m->type < RAFT_MSG_APPEND || m->type > RAFT_MSG_TYPE_MAX || (m->flags & ~RAFT_F_ALL))
        return RAFT_EINVAL;
    m->from = get_u64(&r);
    m->to = get_u64(&r);
    m->term = get_u64(&r);
    m->index = get_u64(&r);
    m->log_term = get_u64(&r);
    m->commit = get_u64(&r);
    m->hint_index = get_u64(&r);
    m->hint_term = get_u64(&r);
    m->ctx = get_u64(&r);
    m->ts = get_u64(&r);
    m->floor = get_u64(&r);
    if (r.err || m->from == 0 || m->to == 0)
        return RAFT_EINVAL;
    if (m->type == RAFT_MSG_APPEND) {
        uint32_t cnt = get_u32(&r);
        if (r.err || cnt > RAFT_MAX_MSG_ENTRIES || cnt > ents_cap)
            return RAFT_EINVAL;
        if (m->index > UINT64_MAX - cnt - 1)
            return RAFT_EINVAL;
        for (i = 0; i < cnt; i++) {
            raft_entry *e = &ents[i];
            e->index = m->index + 1 + i;
            e->term = get_u64(&r);
            e->type = (uint8_t)get_u8(&r);
            e->len = get_u32(&r);
            if (r.err || e->len > RAFT_MAX_ENTRY || e->type > RAFT_ENTRY_NOOP)
                return RAFT_EINVAL;
            e->data = e->len ? get_bytes(&r, e->len) : NULL;
            if (r.err)
                return RAFT_EINVAL;
            /* An entry's term never exceeds the sender's, and terms never
             * go down along the log. */
            if (e->term == 0 || e->term > m->term || (i > 0 && e->term < ents[i - 1].term) ||
                (i == 0 && e->term < m->log_term))
                return RAFT_EINVAL;
        }
        m->n_entries = cnt;
        m->entries = cnt ? ents : NULL;
    } else if (m->type == RAFT_MSG_SNAPSHOT) {
        m->snap.index = get_u64(&r);
        m->snap.term = get_u64(&r);
        conf_get(&r, &m->snap.conf);
        m->offset = get_u64(&r);
        m->total = get_u64(&r);
        m->chunk_len = get_u32(&r);
        if (r.err || m->chunk_len > RAFT_MAX_CHUNK || m->snap.index == 0)
            return RAFT_EINVAL;
        m->chunk = m->chunk_len ? get_bytes(&r, m->chunk_len) : NULL;
        if (r.err || m->offset > m->total || m->chunk_len > m->total - m->offset)
            return RAFT_EINVAL;
        if ((m->flags & RAFT_F_LAST) && m->offset + m->chunk_len != m->total)
            return RAFT_EINVAL;
    } else if (m->type == RAFT_MSG_SNAPSHOT_RESP) {
        m->snap.index = get_u64(&r);
        m->snap.term = get_u64(&r);
        m->offset = get_u64(&r);
    }
    if (r.err || r.off != n)
        return RAFT_EINVAL;
    return RAFT_OK;
}

const char *raft_strerror(int rc)
{
    switch (rc) {
    case RAFT_OK: return TE(server_cluster_log_raft_ok);
    case RAFT_ENOTLEADER: return TE(server_cluster_log_raft_not_leader);
    case RAFT_EBUSY: return TE(server_cluster_log_raft_busy);
    case RAFT_EINVAL: return TE(server_cluster_log_raft_invalid);
    case RAFT_ETOOBIG: return TE(server_cluster_log_raft_too_big);
    case RAFT_ENOMEM: return TE(server_cluster_log_raft_no_memory);
    case RAFT_ENOTREADY: return TE(server_cluster_log_raft_not_ready);
    case RAFT_ECORRUPT: return TE(server_cluster_log_raft_corrupt);
    case RAFT_ELOST: return TE(server_cluster_log_raft_lost);
    case RAFT_EUNKNOWN: return TE(server_cluster_log_raft_outcome_unknown);
    case RAFT_EIO: return TE(server_cluster_log_raft_storage);
    default: return TE(server_cluster_log_raft_unknown);
    }
}

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Replicated key-value state machine. See kv.h. */
#include "cluster/kv.h"

#include <stdlib.h>
#include <string.h>

static void put_u64(buf *b, uint64_t v)
{
    unsigned char t[8];
    int i;
    for (i = 0; i < 8; i++)
        t[i] = (unsigned char)((v >> (8 * i)) & 0xffu);
    buf_put(b, t, 8);
}

static uint64_t get_u64(const unsigned char *p)
{
    uint64_t v = 0;
    int i;
    for (i = 0; i < 8; i++)
        v |= (uint64_t)p[i] << (8 * i);
    return v;
}

void kv_init(kv_store *kv)
{
    memset(kv, 0, sizeof *kv);
}

void kv_free(kv_store *kv)
{
    free(kv->keys);
    free(kv->vals);
    kv_init(kv);
}

/* Position of key, or where it would go. */
static size_t kv_pos(const kv_store *kv, uint64_t key)
{
    size_t lo = 0, hi = kv->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (kv->keys[mid] < key)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

uint64_t kv_get(const kv_store *kv, uint64_t key)
{
    size_t i = kv_pos(kv, key);
    return i < kv->n && kv->keys[i] == key ? kv->vals[i] : 0;
}

static int kv_set(kv_store *kv, uint64_t key, uint64_t val)
{
    size_t i = kv_pos(kv, key);
    if (i < kv->n && kv->keys[i] == key) {
        kv->vals[i] = val;
        return 0;
    }
    if (kv->n >= KV_MAX_KEYS)
        return -1;
    if (kv->n == kv->cap) {
        size_t nc = kv->cap ? kv->cap * 2 : 16;
        uint64_t *nk = realloc(kv->keys, nc * sizeof *nk), *nv;
        if (nk == NULL)
            return -1;
        kv->keys = nk;
        nv = realloc(kv->vals, nc * sizeof *nv);
        if (nv == NULL)
            return -1;
        kv->vals = nv;
        kv->cap = nc;
    }
    memmove(kv->keys + i + 1, kv->keys + i, (kv->n - i) * sizeof *kv->keys);
    memmove(kv->vals + i + 1, kv->vals + i, (kv->n - i) * sizeof *kv->vals);
    kv->keys[i] = key;
    kv->vals[i] = val;
    kv->n++;
    return 0;
}

uint64_t kv_hash(const kv_store *kv)
{
    uint64_t h = 0xcbf29ce484222325ull;
    size_t i;
    for (i = 0; i < kv->n; i++) {
        if (kv->vals[i] == 0)
            continue; /* 0 and missing are the same value */
        h = (h ^ kv->keys[i]) * 0x100000001b3ull;
        h = (h ^ kv->vals[i]) * 0x100000001b3ull;
    }
    return h;
}

static void kv_apply(void *ctx, const raft_entry *e, buf *result)
{
    kv_store *kv = ctx;
    const unsigned char *p = e->data;
    kv->applied = e->index;
    if (e->type != RAFT_ENTRY_NORMAL || e->len < 9)
        return;
    switch (p[0]) {
    case KV_PUT:
        if (e->len == 17)
            kv_set(kv, get_u64(p + 1), get_u64(p + 9));
        break;
    case KV_CAS:
        if (e->len == 25) {
            uint64_t key = get_u64(p + 1), cur = kv_get(kv, key);
            unsigned char ok = cur == get_u64(p + 9);
            if (ok)
                kv_set(kv, key, get_u64(p + 17));
            buf_put(result, &ok, 1);
            put_u64(result, cur);
        }
        break;
    case KV_GET:
        put_u64(result, kv_get(kv, get_u64(p + 1)));
        break;
    default:
        break;
    }
}

static int kv_save(void *ctx, buf *out)
{
    const kv_store *kv = ctx;
    size_t i;
    put_u64(out, kv->applied);
    put_u64(out, kv->n);
    for (i = 0; i < kv->n; i++) {
        put_u64(out, kv->keys[i]);
        put_u64(out, kv->vals[i]);
    }
    return out->err ? -1 : 0;
}

static int kv_restore(void *ctx, const unsigned char *p, size_t n)
{
    kv_store *kv = ctx;
    uint64_t cnt, i;
    if (n < 16)
        return -1;
    cnt = get_u64(p + 8);
    if (cnt > KV_MAX_KEYS || n != 16 + cnt * 16)
        return -1;
    kv->applied = get_u64(p);
    kv->n = 0;
    for (i = 0; i < cnt; i++)
        if (kv_set(kv, get_u64(p + 16 + i * 16), get_u64(p + 24 + i * 16)) != 0)
            return -1;
    return 0;
}

const raft_sm kv_sm = {kv_apply, kv_save, kv_restore};

void kv_cmd_put(buf *b, uint64_t key, uint64_t val)
{
    unsigned char op = KV_PUT;
    buf_put(b, &op, 1);
    put_u64(b, key);
    put_u64(b, val);
}

void kv_cmd_cas(buf *b, uint64_t key, uint64_t expect, uint64_t val)
{
    unsigned char op = KV_CAS;
    buf_put(b, &op, 1);
    put_u64(b, key);
    put_u64(b, expect);
    put_u64(b, val);
}

void kv_cmd_get(buf *b, uint64_t key)
{
    unsigned char op = KV_GET;
    buf_put(b, &op, 1);
    put_u64(b, key);
}

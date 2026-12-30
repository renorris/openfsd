/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Passwords that bcrypt has found right, remembered. See pwmem.h. */
#include "app/pwmem.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "core/thread.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"

#define FIRST_CAP 64u

/* Every entry is in two lists: by when its password last logged in, and by
 * when bcrypt last ran for it. Both begin with the oldest. */
enum { BY_USE, BY_AGE, LISTS };

/* Entries are named by their place in the table plus one; 0 is none. */
typedef struct {
    int cid;
    uint32_t chain;             /* the next one in its bucket, or the next free one */
    uint32_t prev[LISTS], next[LISTS];
    long long at_ms;            /* when bcrypt last ran for it */
    unsigned char hash[32];     /* fingerprint of the stored hash that it is about */
    unsigned char password[32]; /* and of the password that fits it */
} entry;

struct pwmem {
    mutex_t mu; /* everything but key and max, which never change */
    unsigned char key[32];
    size_t max;
    entry *e;
    uint32_t *bucket; /* cap of them, a power of two */
    size_t cap, n;
    uint32_t free_first;
    uint32_t first[LISTS], last[LISTS];
    unsigned long long bcrypts, right, wrong;
};

pwmem *pwmem_new(size_t max)
{
    pwmem *m = calloc(1, sizeof *m);
    if (m == NULL)
        return NULL;
    m->max = max == 0 || max > PWMEM_MAX ? PWMEM_MAX : max;
    if (crypto_random(m->key, sizeof m->key) != 0) {
        free(m);
        return NULL;
    }
    mutex_init(&m->mu);
    return m;
}

/* ---- the table (under the lock) ---- */

static entry *at(pwmem *m, uint32_t i) { return &m->e[i - 1u]; }

static uint32_t *bucket_of(pwmem *m, int cid)
{
    uint32_t h = (uint32_t)cid * 2654435761u;
    return &m->bucket[(h ^ h >> 16) & (uint32_t)(m->cap - 1u)];
}

static uint32_t find(pwmem *m, int cid)
{
    uint32_t i;
    if (m->n == 0)
        return 0;
    for (i = *bucket_of(m, cid); i != 0; i = at(m, i)->chain)
        if (at(m, i)->cid == cid)
            return i;
    return 0;
}

static void list_remove(pwmem *m, int l, uint32_t i)
{
    entry *e = at(m, i);
    if (e->prev[l] != 0)
        at(m, e->prev[l])->next[l] = e->next[l];
    else
        m->first[l] = e->next[l];
    if (e->next[l] != 0)
        at(m, e->next[l])->prev[l] = e->prev[l];
    else
        m->last[l] = e->prev[l];
}

static void list_append(pwmem *m, int l, uint32_t i)
{
    entry *e = at(m, i);
    e->prev[l] = m->last[l];
    e->next[l] = 0;
    if (m->last[l] != 0)
        at(m, m->last[l])->next[l] = i;
    else
        m->first[l] = i;
    m->last[l] = i;
}

/* The table itself; every entry in it is wiped. */
static void drop_table(pwmem *m)
{
    int l;
    if (m->e != NULL)
        crypto_wipe_mem(m->e, m->cap * sizeof *m->e);
    free(m->e);
    free(m->bucket);
    m->e = NULL;
    m->bucket = NULL;
    m->cap = m->n = 0;
    m->free_first = 0;
    for (l = 0; l < LISTS; l++)
        m->first[l] = m->last[l] = 0;
}

static void drop(pwmem *m, uint32_t i)
{
    entry *e = at(m, i);
    uint32_t *p = bucket_of(m, e->cid);
    int l;
    while (*p != i)
        p = &at(m, *p)->chain;
    *p = e->chain;
    for (l = 0; l < LISTS; l++)
        list_remove(m, l, i);
    crypto_wipe_mem(e, sizeof *e);
    e->chain = m->free_first;
    m->free_first = i;
    if (--m->n == 0)
        drop_table(m); /* the memory of a server that nobody uses any more */
}

static int too_old(const entry *e, long long now_ms) { return now_ms - e->at_ms >= PWMEM_KEEP_MS; }

static void drop_old(pwmem *m, long long now_ms)
{
    while (m->first[BY_AGE] != 0 && too_old(at(m, m->first[BY_AGE]), now_ms))
        drop(m, m->first[BY_AGE]);
}

/* Room for more. Not by realloc, which would leave a copy behind. 0 or -1. */
static int grow(pwmem *m)
{
    size_t cap = m->cap ? m->cap * 2u : FIRST_CAP, k;
    entry *e = calloc(cap, sizeof *e);
    uint32_t *b = calloc(cap, sizeof *b);
    if (e == NULL || b == NULL) {
        free(e);
        free(b);
        return -1;
    }
    if (m->cap) {
        memcpy(e, m->e, m->cap * sizeof *e);
        crypto_wipe_mem(m->e, m->cap * sizeof *m->e);
    }
    free(m->e);
    free(m->bucket);
    m->e = e;
    m->bucket = b;
    k = m->cap; /* it grows only when it is full, so every old place is taken */
    m->cap = cap;
    for (; k > 0; k--) {
        uint32_t *p = bucket_of(m, e[k - 1u].cid);
        e[k - 1u].chain = *p;
        *p = (uint32_t)k;
    }
    for (k = cap; k > m->n; k--) {
        e[k - 1u].chain = m->free_first;
        m->free_first = (uint32_t)k;
    }
    return 0;
}

static void remember(pwmem *m, int cid, const unsigned char hash[32], const unsigned char password[32],
                     long long now_ms)
{
    uint32_t i = find(m, cid), *p;
    entry *e;
    int l;
    if (i != 0)
        drop(m, i); /* its password was changed, or two checks ran at once */
    if (m->n >= m->max)
        drop(m, m->first[BY_USE]);
    if (m->free_first == 0 && grow(m) != 0)
        return; /* bcrypt runs again next time: that is all it costs */
    i = m->free_first;
    e = at(m, i);
    m->free_first = e->chain;
    e->cid = cid;
    e->at_ms = now_ms;
    memcpy(e->hash, hash, 32);
    memcpy(e->password, password, 32);
    p = bucket_of(m, cid);
    e->chain = *p;
    *p = i;
    for (l = 0; l < LISTS; l++)
        list_append(m, l, i);
    m->n++;
}

/* ---- fingerprints ---- */

static size_t put_number(unsigned char *p, unsigned long long v)
{
    int i;
    for (i = 0; i < 8; i++)
        p[i] = (unsigned char)(v >> (8 * i));
    return 8;
}

/* What each is about comes first and every part has its length before it, so
 * that no two things give one message. stored is a whole bcrypt hash. */
static void fingerprints(const pwmem *m, int cid, slice stored, slice password, unsigned char of_hash[32],
                         unsigned char of_password[32])
{
    unsigned char msg[1 + 8 + 8 + BCRYPT_HASH_LEN + 8 + BCRYPT_KEY_LEN];
    size_t n = 1;
    n += put_number(msg + n, (unsigned long long)cid);
    n += put_number(msg + n, stored.n);
    memcpy(msg + n, stored.p, stored.n);
    n += stored.n;
    msg[0] = 'h';
    hmac_sha256(m->key, sizeof m->key, msg, n, of_hash);
    n += put_number(msg + n, BCRYPT_KEY_LEN);
    bcrypt_key(password, msg + n);
    n += BCRYPT_KEY_LEN;
    msg[0] = 'p';
    hmac_sha256(m->key, sizeof m->key, msg, n, of_password);
    crypto_wipe_mem(msg, sizeof msg);
}

/* ---- */

/* bcrypt_verify refuses the others without any work. */
static int usable(slice stored)
{
    int cost = bcrypt_cost(stored);
    return cost >= 0 && cost <= BCRYPT_MAX_VERIFY_COST;
}

/* With the lock. 1 right, 0 wrong, -1 not remembered. */
static int recall(pwmem *m, int cid, const unsigned char of_hash[32], const unsigned char of_password[32],
                  long long now_ms)
{
    uint32_t i;
    drop_old(m, now_ms);
    i = find(m, cid);
    if (i != 0 && (too_old(at(m, i), now_ms) || !crypto_ct_equal(at(m, i)->hash, of_hash, 32))) {
        drop(m, i);
        i = 0;
    }
    if (i == 0)
        return -1;
    if (!crypto_ct_equal(at(m, i)->password, of_password, 32))
        return 0;
    m->right++;
    list_remove(m, BY_USE, i);
    list_append(m, BY_USE, i);
    return 1;
}

int pwmem_knows(pwmem *m, int cid, slice password, slice stored, long long now_ms)
{
    unsigned char of_hash[32], of_password[32];
    int ok;
    if (m == NULL || !usable(stored))
        return 0;
    fingerprints(m, cid, stored, password, of_hash, of_password);
    mutex_lock(&m->mu);
    ok = recall(m, cid, of_hash, of_password, now_ms) == 1;
    mutex_unlock(&m->mu);
    crypto_wipe_mem(of_hash, sizeof of_hash);
    crypto_wipe_mem(of_password, sizeof of_password);
    return ok;
}

int pwmem_verify(pwmem *m, int cid, slice password, slice stored, long long now_ms, int *ran)
{
    unsigned char of_hash[32], of_password[32];
    int ok;
    if (ran != NULL)
        *ran = usable(stored);
    if (m == NULL || !usable(stored))
        return bcrypt_verify(password, stored);
    fingerprints(m, cid, stored, password, of_hash, of_password);
    mutex_lock(&m->mu);
    ok = recall(m, cid, of_hash, of_password, now_ms);
    m->bcrypts += ok < 0;
    m->wrong += ok == 0;
    mutex_unlock(&m->mu);
    if (ok >= 0) {
        if (ran != NULL)
            *ran = 0;
    } else if ((ok = bcrypt_verify(password, stored)) == 1) {
        mutex_lock(&m->mu);
        remember(m, cid, of_hash, of_password, now_ms);
        mutex_unlock(&m->mu);
    }
    crypto_wipe_mem(of_hash, sizeof of_hash);
    crypto_wipe_mem(of_password, sizeof of_password);
    return ok;
}

void pwmem_get_stats(pwmem *m, pwmem_stats *out)
{
    memset(out, 0, sizeof *out);
    if (m == NULL)
        return;
    mutex_lock(&m->mu);
    out->entries = m->n;
    out->bcrypts = m->bcrypts;
    out->right = m->right;
    out->wrong = m->wrong;
    mutex_unlock(&m->mu);
}

void pwmem_free(pwmem *m)
{
    if (m == NULL)
        return;
    drop_table(m);
    mutex_destroy(&m->mu);
    crypto_wipe_mem(m, sizeof *m);
    free(m);
}

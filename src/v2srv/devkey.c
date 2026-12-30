/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: device keys (docs/protocol-v2.md, DEVICE_KEY_REGISTER and
 * LOGIN auth 3).
 *
 * A client that logged in with a password or token registers an Ed25519
 * public key, proving possession by signing the connection's Noise
 * handshake hash. Later logins send the key and a signature over the new
 * connection's handshake hash instead of a password.
 *
 * Keys are kept in the store's key/value settings table, one row per key:
 *
 *   key    v2.devkey.<cid>.<key text>        (key text: docs/crypto.md)
 *   value  <token epoch> <registered unix s> <device name>
 *
 * so they need no schema change and replicate with the store. The account's
 * token epoch is recorded: anything that invalidates the account's tokens
 * (a password change bumps the epoch) invalidates its device keys too.
 */
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "core/text.h"
#include "crypto/aead.h"
#include "crypto/crypto.h"
#include "text/server.h"
#include "v2srv/internal.h"
#include "v2srv/p2p.h"

#define DEVKEY_PREFIX "v2.devkey."
#define DEVKEY_ROW_MAX 160

static size_t row_key(char *out, size_t cap, int cid, const uint8_t pub[32])
{
    char kt[KEY_TEXT_LEN + 1];
    size_t n;
    v2s_strcpy(out, cap, DEVKEY_PREFIX);
    n = strlen(out);
    n = v2s_putu(out, cap, n, (unsigned long long)(cid > 0 ? cid : 0), 10);
    if (n + 1u + KEY_TEXT_LEN + 1u > cap)
        return 0;
    out[n++] = '.';
    key_text_format(kt, pub);
    memcpy(out + n, kt, KEY_TEXT_LEN + 1u);
    return n + KEY_TEXT_LEN;
}

/* Leading decimal of s (the token epoch); -1 if none. */
static long long leading_number(const char *s)
{
    long long v = 0;
    int any = 0;
    while (*s >= '0' && *s <= '9' && v < 100000000000000LL) {
        v = v * 10 + (*s++ - '0');
        any = 1;
    }
    return any ? v : -1;
}

int v2s_devkey_check(store *db, int cid, const uint8_t pub[32], const uint8_t hash[64], const uint8_t sig[64],
                     fsd_auth_result *res)
{
    char key[DEVKEY_ROW_MAX], val[DEVKEY_ROW_MAX];
    store_user u;
    int rc;
    memset(res, 0, sizeof *res);
    if (db == NULL || cid < 1 || ed25519_verify(sig, pub, hash, 64) != 0)
        return -1;
    if (row_key(key, sizeof key, cid, pub) == 0)
        return -1;
    if ((rc = store_config_get(db, key, val, sizeof val)) != 0 || (rc = store_user_get(db, cid, &u)) != 0) {
        res->unavailable = rc != STORE_NOT_FOUND; /* the key may well be good: its client asks again */
        return -1;
    }
    if (leading_number(val) != (long long)u.token_epoch)
        return -1; /* registered before the account's credentials changed */
    res->ok = 1;
    res->max_rating = u.network_rating;
    res->epoch = (unsigned)u.token_epoch;
    v2s_strcpy(res->first_name, sizeof res->first_name, u.first_name);
    v2s_strcpy(res->last_name, sizeof res->last_name, u.last_name);
    (void)store_language_get(db, cid, res->language, sizeof res->language); /* unread: none */
    return 0;
}

/* ---- registration ---------------------------------------------------------------------- */

#define DEVKEY_PER_SESSION 4u

typedef struct {
    v2s_job j;
    store *db;
    uint64_t session;
    int cid;
    uint32_t epoch;
    uint8_t pub[32];
    char name[33];
    long long now_s;
    int rc;
} reg_job;

int v2srv_devkey_check(store *db, int cid, const uint8_t pub[32], const uint8_t hash[64], const uint8_t sig[64],
                       fsd_auth_result *res)
{
    return v2s_devkey_check(db, cid, pub, hash, sig, res);
}

typedef struct {
    long long epoch;
    unsigned n;
} key_count;

static void count_key(void *ctx, const char *key, const char *value)
{
    key_count *k = ctx;
    (void)key;
    if (leading_number(value) == k->epoch)
        k->n++; /* rows of an earlier epoch are retired: they do not count */
}

int v2srv_devkey_store(store *db, int cid, const uint8_t pub[32], const char *name, long long now_s)
{
    return v2srv_devkey_store_of(db, cid, NULL, pub, name, now_s);
}

int v2srv_devkey_store_of(store *db, int cid, const uint32_t *epoch, const uint8_t pub[32], const char *name,
                          long long now_s)
{
    char key[DEVKEY_ROW_MAX], val[DEVKEY_ROW_MAX];
    store_user u;
    size_t n;
    if (db == NULL || row_key(key, sizeof key, cid, pub) == 0)
        return V2_EC_INTERNAL;
    if (store_user_get(db, cid, &u) != 0)
        return V2_EC_AUTH_FAILED; /* not an account of this server's store (e.g. an external auth backend) */
    if (epoch != NULL && v2s_epoch_before(*epoch, (uint32_t)u.token_epoch))
        return V2_EC_AUTH_FAILED; /* its session is about to end: with the key it would be back */
    if (store_config_get(db, key, val, sizeof val) != 0) {
        /* A new key: at most V2SRV_DEVKEYS_PER_ACCOUNT live ones. The rows
         * of one account sit under one prefix: an index range, not a scan. */
        char prefix[DEVKEY_ROW_MAX];
        key_count kc;
        v2s_strcpy(prefix, sizeof prefix, DEVKEY_PREFIX);
        n = v2s_putu(prefix, sizeof prefix, strlen(prefix), (unsigned long long)cid, 10);
        prefix[n++] = '.';
        prefix[n] = '\0';
        kc.epoch = (long long)(u.token_epoch > 0 ? u.token_epoch : 0);
        kc.n = 0;
        if (store_config_prefix(db, prefix, count_key, &kc) != 0)
            return V2_EC_UNAVAILABLE;
        if (kc.n >= V2SRV_DEVKEYS_PER_ACCOUNT)
            return V2_EC_SERVER_FULL;
    }
    n = v2s_putu(val, sizeof val, 0, (unsigned long long)(u.token_epoch > 0 ? u.token_epoch : 0), 10);
    val[n++] = ' ';
    n = v2s_putu(val, sizeof val, n, (unsigned long long)(now_s > 0 ? now_s : 0), 10);
    val[n++] = ' ';
    v2s_strcpy(val + n, sizeof val - n, name);
    return store_config_set(db, key, val) == 0 ? V2_EC_OK : V2_EC_UNAVAILABLE;
}

static void reg_run(v2s_job *vj)
{
    reg_job *r = (reg_job *)vj;
    r->rc = v2srv_devkey_store_of(r->db, r->cid, &r->epoch, r->pub, r->name, r->now_s);
}

static void reg_finish(reg_job *r)
{
    v2s_sess *s = v2s_find(r->j.v, r->session);
    if (s != NULL && v2s_online(s)) {
        v2_msg m;
        v2_msg_init(&m, V2_MSG_DEVICE_KEY_RESULT);
        m.u.device_key_result.result = (uint8_t)r->rc;
        m.u.device_key_result.key = slice_make((const char *)r->pub, 32);
        (void)v2s_send(s, &m);
        if (r->rc == V2_EC_OK) {
            log_info(TE(server_v2_log_device_key_registered), s->label, s->cid);
            v2s_p2p_device_ok(s, r->pub); /* proven in this session: peer to peer may use it */
        } else if (r->rc == V2_EC_SERVER_FULL) {
            log_info(TE(server_v2_log_device_key_refused), s->label, s->cid, V2SRV_DEVKEYS_PER_ACCOUNT);
        }
    }
    free(r);
}

static void reg_done(v2s_job *vj) { reg_finish((reg_job *)vj); }

/* The keys are kept elsewhere (an edge: the core has the store). */
static void reg_hook_done(void *ctx, int rc)
{
    reg_job *r = ctx;
    r->rc = rc;
    reg_finish(r);
}

static void reg_answer(v2s_sess *s, uint8_t code, slice key)
{
    v2_msg m;
    v2_msg_init(&m, V2_MSG_DEVICE_KEY_RESULT);
    m.u.device_key_result.result = code;
    m.u.device_key_result.key = key;
    (void)v2s_send(s, &m);
}

void v2s_devkey_register(v2s_sess *s, const v2_msg *m)
{
    v2srv *v = s->srv;
    const v2_device_key *k = &m->u.device_key;
    uint8_t hash[64];
    reg_job *r;
    size_t i, n;
    memset(hash, 0, sizeof hash);
    if (!v2s_online(s) || k->key.n != 32 || k->proof.n != 64) {
        reg_answer(s, V2_EC_SYNTAX, k->key.n == 32 ? k->key : slice_make((const char *)hash, 32));
        return;
    }
    if (s->devkey_regs >= DEVKEY_PER_SESSION) {
        reg_answer(s, V2_EC_RATE_LIMITED, k->key); /* each one writes a row */
        return;
    }
    s->devkey_regs++;
    if (s->conn == NULL || tp_conn_handshake_hash(s->conn, hash) != 0 ||
        ed25519_verify((const uint8_t *)k->proof.p, (const uint8_t *)k->key.p, hash, sizeof hash) != 0) {
        reg_answer(s, V2_EC_AUTH_FAILED, k->key);
        return;
    }
    r = calloc(1, sizeof *r);
    if (r == NULL) {
        reg_answer(s, V2_EC_INTERNAL, k->key);
        return;
    }
    r->j.run = reg_run;
    r->j.done = reg_done;
    r->db = v2s_db(v);
    r->session = s->id;
    r->cid = s->cid;
    r->epoch = s->epoch;
    memcpy(r->pub, k->key.p, 32);
    /* The name goes into a space-separated row: printable bytes only. */
    for (i = 0, n = 0; i < k->name.n && n < sizeof r->name - 1u; i++) {
        unsigned char c = (unsigned char)k->name.p[i];
        r->name[n++] = c >= 0x20 && c != 0x7f ? (char)c : ' ';
    }
    r->name[n] = '\0';
    r->now_s = v2s_unix_ms(v) / 1000;
    if (v->cfg.hooks.devkey_put != NULL) {
        r->j.v = v;
        v->cfg.hooks.devkey_put(v->cfg.hooks.ud, r->cid, r->epoch, r->pub, r->name, reg_hook_done, r);
        return;
    }
    v2s_submit(v, &r->j);
}

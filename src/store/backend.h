/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What a storage backend implements (see store.h for the contract).
 *
 * The front end (store.c) checks arguments and computes every value that
 * varies (the clock, random token epochs) before it calls an op, so each
 * write op is a deterministic function of its arguments and the current
 * rows. Backends must keep it that way: no clock, no CSPRNG, no SQL
 * function that reads either, inside a write.
 */
#ifndef OPENFSD_STORE_BACKEND_H
#define OPENFSD_STORE_BACKEND_H

#include "store/store.h"

typedef struct store_ops store_ops;

/* Every backend's handle starts with this, zeroed but for ops. */
struct store {
    const store_ops *ops;
    struct store_gate *gate; /* store.c's: store_freeze */
};

struct store_ops {
    const char *name;
    void (*close)(store *s);
    int (*ping)(store *s);
    int (*begin)(store *s);
    int (*commit)(store *s);
    int (*rollback)(store *s);

    int (*user_get)(store *s, int cid, store_user *out);
    /* Every field as given; cid 0 = assign the next CID and write it back. */
    int (*user_insert)(store *s, store_user *u);
    int (*user_update)(store *s, const store_user *u); /* every column but cid, created_at */
    int (*user_delete)(store *s, int cid);
    int (*user_count)(store *s, int *out);
    int (*user_list)(store *s, const char *query, int offset, store_user *out, int cap, int *n, int *total);

    int (*config_get)(store *s, const char *key, char *out, size_t cap);
    int (*config_set)(store *s, const char *key, const char *value);
    int (*config_each)(store *s, void (*fn)(void *ctx, const char *key, const char *value), void *ctx);
    /* Rows with lo <= key < hi (bytewise), ordered by key. */
    int (*config_range)(store *s, const char *lo, const char *hi,
                        void (*fn)(void *ctx, const char *key, const char *value), void *ctx);

    int (*session_create)(store *s, const unsigned char id_hash[32], int cid, const unsigned char csrf[32],
                          long long expires_at);
    int (*session_get)(store *s, const unsigned char id_hash[32], int *cid, unsigned char csrf[32],
                       long long *expires_at);
    int (*session_delete)(store *s, const unsigned char id_hash[32]);
    int (*session_delete_cid)(store *s, int cid);
    int (*session_delete_cid_except)(store *s, int cid, const unsigned char keep[32]); /* keep never NULL */
    int (*session_purge)(store *s, long long now);
    /* The id hashes of cid's sessions beyond the `keep` that expire last: at
     * most cap of them, those that expire next to the kept ones first. */
    int (*session_beyond)(store *s, int cid, int keep, unsigned char (*out)[32], int cap, int *n);

    int (*token_create)(store *s, int cid, const char *name, const unsigned char hash[32], long long created_at,
                        long long expires_at, long long *id);
    int (*token_find)(store *s, const unsigned char hash[32], long long now, store_token *out);
    int (*token_list)(store *s, int cid, store_token *out, int cap, int *n);
    int (*token_delete)(store *s, long long id, int cid);
    int (*token_delete_cid)(store *s, int cid);
    int (*token_purge)(store *s, long long now);
    int (*token_count)(store *s, int cid, int *out);

    int (*fp_put)(store *s, store_flightplan *fp, long long now);
    /* callsign: the key's, already upper-cased and checked (store.c) */
    int (*fp_get)(store *s, int cid, const char *callsign, store_flightplan *out);
    int (*fp_list_cid)(store *s, int cid, int offset, store_flightplan *out, int cap, int *n);
    int (*fp_touch)(store *s, int cid, const char *callsign, long long session, long long now);
    int (*fp_delete)(store *s, int cid, const char *callsign);
    int (*fp_purge)(store *s, long long before);

    int (*sector_claim)(store *s, const store_sector *c, long long now, store_sector *out);
    int (*sector_release)(store *s, const char *name, long long session);
    int (*sector_get)(store *s, const char *name, store_sector *out);
    int (*sector_list)(store *s, store_sector *out, int cap, int *n);

    int (*booking_create)(store *s, store_booking *b);
    int (*booking_delete)(store *s, long long id, int cid);
    int (*booking_list)(store *s, long long from, long long to, store_booking *out, int cap, int *n);

    int (*ban_add)(store *s, store_ban *b);
    int (*ban_lift)(store *s, long long id);
    int (*ban_find)(store *s, const char *kind, const char *target, long long now, store_ban *out);
    int (*ban_list)(store *s, int offset, store_ban *out, int cap, int *n, int *total);

    int (*block_set)(store *s, int cid, int blocked_cid, int on, long long now);
    int (*block_list)(store *s, int cid, int *out, int cap, int *n);

    int (*language_set)(store *s, int cid, const char *tag); /* "" = none */
    int (*language_get)(store *s, int cid, char *out, size_t cap); /* out is "" when called */

    int (*audit_append)(store *s, store_audit *a);
    int (*audit_list)(store *s, long long before_id, store_audit *out, int cap, int *n);

    int (*dump)(store *s, const store_table *t, int (*fn)(void *ctx, const store_value *row), void *ctx);
    int (*load)(store *s, const store_table *t, const store_value *row);

    /* Optional (NULL: always available). See store_unavailable. */
    const char *(*unavailable)(store *s);
};

/* Backend constructors, NULL on failure (logged): sqlite_store_open is in
 * db/db.h. */
#ifdef OPENFSD_PG
store *pg_store_open(const store_options *o); /* src/store/pg.c */
/* Tests: drop a schema made by pg_schema (and everything in it). */
int pg_store_drop_schema(const char *spec, const char *schema);
#endif

/* Copy text into out[cap], cut to fit, always terminated. */
void store_copy_text(char *out, size_t cap, const char *in, size_t n);

#endif
